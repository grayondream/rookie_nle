#include "graph/composite_node.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "algorithm/compositor.h"
#include "graph/node_utils.h"

namespace rookie::nle {

struct CompositeNode::Runtime {
    std::optional<Compositor> compositor{};
    std::optional<TransitionRenderer> transition_renderer{};
};

CompositeNode::CompositeNode(NodeId id, PortDesc output_desc, FrameMapper mapper,
                             int input_count, AlgorithmBackendKind backend_kind)
    : NodeBase(id, input_count > 0 ? input_count : 0),
      output_desc_(output_desc),
      mapper_(std::move(mapper)),
      backend_kind_(backend_kind),
      runtime_(std::make_unique<Runtime>()) {
    layers_.resize(static_cast<std::size_t>(input_count > 0 ? input_count : 0));
}

CompositeNode::~CompositeNode() = default;

void CompositeNode::set_layer(int port, CompositeLayer layer) {
    if (port < 0 || port >= input_count()) {
        return;
    }
    layers_[static_cast<std::size_t>(port)] = layer;
}

void CompositeNode::add_transition(CompositeTransition transition) {
    transitions_.push_back(transition);
}

PortDesc CompositeNode::input_desc(int index) const {
    (void)index;
    return output_desc_;
}

PortDesc CompositeNode::output_desc(int index) const {
    (void)index;
    return output_desc_;
}

GpuWorkDesc CompositeNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::Render;
    for (const ResourceSlot& slot : input_slots()) {
        if (!slot.is_nil()) {
            work.inputs.push_back(slot);
        }
    }
    work.outputs = {ResourceSlot{id_, 0}};
    work.params = signature_param_block(content_signature());
    work.required_caps = kGpuCapRender;
    return work;
}

void CompositeNode::execute(FrameContext& context) {
    const FrameNumber local_frame = mapper_.map(context.frame);
    for (const CompositeTransition& transition : transitions_) {
        if (!transition.mix_range.contains(local_frame)) {
            continue;
        }
        const FrameData* previous = fetch_input(context, transition.from_port);
        const FrameData* next = fetch_input(context, transition.to_port);
        if (previous == nullptr && next == nullptr) {
            continue;
        }
        if (previous == nullptr) {
            FrameData output = *next;
            output.desc = output_desc_;
            store_output(context, std::move(output));
            return;
        }
        if (next == nullptr) {
            FrameData output = *previous;
            output.desc = output_desc_;
            store_output(context, std::move(output));
            return;
        }
        if (!runtime_->transition_renderer.has_value()) {
            auto created = TransitionRenderer::create(backend_kind_);
            if (!created.ok()) {
                context.record_error(ErrorCategory::Frame, created.status().code(),
                                     created.status().message(), id_);
                return;
            }
            runtime_->transition_renderer.emplace(std::move(created).value());
        }
        const float progress =
            static_cast<float>(local_frame - transition.mix_range.start) /
            static_cast<float>(transition.mix_range.duration);
        TransitionRequest request;
        request.previous = previous;
        request.next = next;
        request.kind = transition.kind;
        request.progress = progress;
        FrameData output;
        const base::Status rendered =
            runtime_->transition_renderer->render(request, output);
        if (!rendered.ok()) {
            context.record_error(ErrorCategory::Frame, rendered.code(), rendered.message(), id_);
            return;
        }
        output.desc = output_desc_;
        ContentHasher hasher;
        hasher.add_u64(output.content_signature.hi);
        hasher.add_u64(output.content_signature.lo);
        hasher.add_i64(local_frame);
        hasher.add_u64(static_cast<std::uint64_t>(transition.kind));
        output.content_signature = hasher.finish();
        store_output(context, std::move(output));
        return;
    }

    if (!runtime_->compositor.has_value()) {
        auto created = Compositor::create(backend_kind_);
        if (!created.ok()) {
            context.record_error(ErrorCategory::Frame, created.status().code(),
                                 created.status().message(), id_);
            return;
        }
        runtime_->compositor.emplace(std::move(created).value());
    }
    CompositorRequest request;
    request.output_desc = output_desc_;
    for (int port = 0; port < input_count(); ++port) {
        const FrameData* input = fetch_input(context, port);
        if (input == nullptr) {
            continue;
        }
        const CompositeLayer& layer = layers_[static_cast<std::size_t>(port)];
        if (!layer.active_range.empty() && !layer.active_range.contains(local_frame)) {
            continue;
        }
        request.layers.push_back(CompositorLayer{input, layer.opacity});
    }
    FrameData accumulator;
    const base::Status composed = runtime_->compositor->composite(request, accumulator);
    if (!composed.ok()) {
        context.record_error(ErrorCategory::Frame, composed.code(), composed.message(), id_);
        return;
    }
    accumulator.desc = output_desc_;
    ContentHasher hasher;
    hasher.add_u64(accumulator.content_signature.hi);
    hasher.add_u64(accumulator.content_signature.lo);
    hasher.add_i64(local_frame);
    hasher.add_u64(static_cast<std::uint64_t>(input_count()));
    accumulator.content_signature = hasher.finish();
    store_output(context, std::move(accumulator));
}

ContentSignature CompositeNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string("composite_node");
    hasher.add_bool(layer_stack_);
    hash_port_desc(hasher, output_desc_);
    hasher.add_u64(mapper_.signature().hi);
    hasher.add_u64(mapper_.signature().lo);
    hasher.add_u64(layers_.size());
    for (const CompositeLayer& layer : layers_) {
        hasher.add_i64(layer.active_range.start);
        hasher.add_i64(layer.active_range.duration);
        hasher.add_i64(layer.layer);
        hasher.add_float(layer.opacity);
    }
    hasher.add_u64(transitions_.size());
    for (const CompositeTransition& transition : transitions_) {
        hasher.add_i64(transition.from_port);
        hasher.add_i64(transition.to_port);
        hasher.add_u64(static_cast<std::uint64_t>(transition.kind));
        hasher.add_i64(transition.mix_range.start);
        hasher.add_i64(transition.mix_range.duration);
    }
    return hasher.finish();
}

}  // namespace rookie::nle
