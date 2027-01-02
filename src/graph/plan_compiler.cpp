#include "graph/plan_compiler.h"

#include "graph/render_node_adapter.h"

namespace rookie::nle {

std::size_t PlanKeyHash::operator()(const PlanKey& key) const noexcept {
    ContentHasher hasher;
    hasher.add_u64(key.timeline_version);
    hasher.add_i64(key.range.start);
    hasher.add_i64(key.range.duration);
    hasher.add_i64(key.output.resolution.width);
    hasher.add_i64(key.output.resolution.height);
    hasher.add_u64(static_cast<std::uint64_t>(key.output.pixel_format));
    hasher.add_i64(key.output.frame_rate.num);
    hasher.add_i64(key.output.frame_rate.den);
    hasher.add_u64(static_cast<std::uint64_t>(key.output.media));
    return static_cast<std::size_t>(hasher.finish().hi);
}

base::Result<ExecutionPlan> PlanCompiler::compile(const Timeline& timeline, const FrameRange& range,
                                                  const OutputSpec& spec) const {
    if (!spec.valid()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "output spec is invalid");
    }
    if (!range.valid() || range.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "output frame range is invalid or empty");
    }
    auto built = builder_.build(timeline, range, spec);
    if (!built.ok()) {
        return built.status();
    }
    const auto graph = built.value();
    auto order = graph->topological_order();
    if (!order.ok()) {
        return order.status();
    }
    const base::Status validation = graph->validate();
    if (!validation.ok()) {
        return validation;
    }

    ExecutionPlan plan;
    plan.timeline_version = timeline.version;
    plan.output_range = range;
    plan.output_spec = spec;
    plan.order = std::move(order).value();
    plan.graph = graph;
    for (NodeId id : plan.order) {
        const auto node = graph->find_node(id);
        if (node == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "plan references missing graph node");
        }
        if (const auto lease = node->lease(); lease.has_value()) {
            plan.leases.push_back(*lease);
        }
    }

    const auto is_render_node = [&](const std::shared_ptr<INode>& node) {
        if (std::dynamic_pointer_cast<RenderNodeAdapter>(node) != nullptr) {
            return true;
        }
        switch (node->type()) {
            case NodeType::Effect:
            case NodeType::Sticker:
            case NodeType::Composite:
            case NodeType::Convert:
                return true;
            default:
                return false;
        }
    };
    const auto desc_compatible = [](const PortDesc& output, const PortDesc& input) {
        if (output.resolution.width <= 0 || output.resolution.height <= 0 ||
            input.resolution.width <= 0 || input.resolution.height <= 0) {
            return true;
        }
        return output.compatible_with(input);
    };
    for (const NodeId& id : plan.order) {
        const auto node = graph->find_node(id);
        if (node == nullptr || !is_render_node(node)) {
            continue;
        }
        plan.ordered_render_nodes.push_back(id);
        const GpuWorkDesc work = node->gpu_work();
        const bool gpu = work.required_caps != 0;
        const bool caps_compatible =
            plan.render_stages.empty() ||
            (plan.render_stages.back().gpu == gpu && plan.render_stages.back().fusible);
        bool compatible = false;
        if (!plan.render_stages.empty() && caps_compatible &&
            !plan.render_stages.back().nodes.empty()) {
            const auto previous = graph->find_node(plan.render_stages.back().nodes.back());
            if (previous != nullptr) {
                const GpuWorkDesc previous_work = previous->gpu_work();
                const bool same_kind = previous_work.kind == work.kind &&
                                       previous_work.required_caps == work.required_caps;
                const bool same_ports =
                    node->input_count() == 0 ||
                    desc_compatible(previous->output_desc(0), node->input_desc(0));
                compatible = same_kind && same_ports;
            }
        }
        if (compatible) {
            plan.render_stages.back().nodes.push_back(id);
        } else {
            RenderStage stage;
            stage.gpu = gpu;
            stage.fusible = true;
            stage.nodes.push_back(id);
            plan.render_stages.push_back(std::move(stage));
        }
    }
    return plan;
}

base::Result<std::shared_ptr<const ExecutionPlan>> PlanCompiler::compile_cached(
    const Timeline& timeline, const FrameRange& range, const OutputSpec& spec) const {
    const PlanKey key{timeline.version, range, spec};
    {
        const std::lock_guard<std::mutex> lock(cache_mutex_);
        const auto iterator = cache_.find(key);
        if (iterator != cache_.end()) {
            return iterator->second;
        }
    }
    auto compiled = compile(timeline, range, spec);
    if (!compiled.ok()) {
        return compiled.status();
    }
    auto shared = std::make_shared<const ExecutionPlan>(std::move(compiled).value());
    {
        const std::lock_guard<std::mutex> lock(cache_mutex_);
        cache_[key] = shared;
    }
    return shared;
}

void PlanCompiler::clear_cache() const {
    const std::lock_guard<std::mutex> lock(cache_mutex_);
    cache_.clear();
}

void PlanCompiler::invalidate_version(TimelineVersion version) const {
    const std::lock_guard<std::mutex> lock(cache_mutex_);
    for (auto iterator = cache_.begin(); iterator != cache_.end();) {
        if (iterator->first.timeline_version == version) {
            iterator = cache_.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

}  // namespace rookie::nle
