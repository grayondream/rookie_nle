#include "graph/effect_node.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "algorithm/image_effect.h"
#include "graph/node_utils.h"

namespace rookie::nle {
namespace {

bool is_model_effect(EffectType type) {
    return type == EffectType::ModelSegmentation || type == EffectType::ModelGeneric;
}

}  // namespace

struct EffectNode::Runtime {
    std::optional<ImageEffect> processor{};
};

EffectNode::EffectNode(NodeId id, Effect effect, FrameRange clip_range, PortDesc desc,
                       FrameMapper mapper, AlgorithmBackendKind backend_kind)
    : NodeBase(id, 1),
      effect_(std::move(effect)),
      clip_range_(clip_range),
      desc_(desc),
      mapper_(std::move(mapper)),
      backend_kind_(backend_kind),
      runtime_(std::make_unique<Runtime>()) {}

EffectNode::~EffectNode() = default;

PortDesc EffectNode::input_desc(int index) const {
    (void)index;
    return desc_;
}

PortDesc EffectNode::output_desc(int index) const {
    (void)index;
    return desc_;
}

GpuWorkDesc EffectNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::Compute;
    work.inputs = input_slots();
    work.outputs = {ResourceSlot{id_, 0}};
    work.params = signature_param_block(effect_.params.signature());
    work.required_caps = is_model_effect(effect_.type) ? kGpuCapInfer : kGpuCapCompute;
    return work;
}

void EffectNode::execute(FrameContext& context) {
    const FrameData* input = fetch_input(context, 0);
    if (input == nullptr) {
        context.record_error(ErrorCategory::Frame, base::ErrorCode::kInvalidArgument,
                             "effect input is missing", id_);
        return;
    }
    FrameData output = *input;
    output.desc = desc_;
    const FrameNumber timeline_frame = mapper_.map(context.frame);
    if (!effect_.active_at(timeline_frame, clip_range_)) {
        store_output(context, std::move(output));
        return;
    }
    if (!runtime_->processor.has_value()) {
        auto created = ImageEffect::create(effect_.type, backend_kind_);
        if (!created.ok()) {
            context.record_error(ErrorCategory::Frame, created.status().code(),
                                 created.status().message(), id_);
            return;
        }
        runtime_->processor.emplace(std::move(created).value());
    }
    ImageEffectRequest request;
    request.input = input;
    request.output_desc = desc_;
    request.effect = effect_;
    request.timeline_frame = timeline_frame;
    const base::Status applied = runtime_->processor->apply(request, output);
    if (!applied.ok()) {
        context.record_error(ErrorCategory::Frame, applied.code(), applied.message(), id_);
        return;
    }
    output.desc = desc_;
    ContentHasher hasher;
    hasher.add_u64(input->content_signature.hi);
    hasher.add_u64(input->content_signature.lo);
    hasher.add_u64(effect_.params.signature().hi);
    hasher.add_u64(effect_.params.signature().lo);
    hasher.add_u64(static_cast<std::uint64_t>(effect_.type));
    hasher.add_i64(timeline_frame);
    output.content_signature = hasher.finish();
    store_output(context, std::move(output));
}

ContentSignature EffectNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string("effect_node");
    hasher.add_u64(static_cast<std::uint64_t>(effect_.type));
    hasher.add_u64(effect_.params.signature().hi);
    hasher.add_u64(effect_.params.signature().lo);
    hasher.add_i64(effect_.active_range.start);
    hasher.add_i64(effect_.active_range.duration);
    hasher.add_i64(clip_range_.start);
    hasher.add_i64(clip_range_.duration);
    hasher.add_u64(mapper_.signature().hi);
    hasher.add_u64(mapper_.signature().lo);
    hash_port_desc(hasher, desc_);
    return hasher.finish();
}

}  // namespace rookie::nle
