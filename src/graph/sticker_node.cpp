#include "graph/sticker_node.h"

#include <optional>
#include <string>
#include <utility>

#include "algorithm/sticker_renderer.h"
#include "graph/node_utils.h"

namespace rookie::nle {

struct StickerNode::Runtime {
    std::optional<StickerRenderer> renderer{};
};

StickerNode::StickerNode(NodeId id, Effect effect, FrameRange clip_range, PortDesc desc,
                         FrameMapper mapper, AlgorithmBackendKind backend_kind)
    : NodeBase(id, 1),
      effect_(std::move(effect)),
      clip_range_(clip_range),
      desc_(desc),
      mapper_(std::move(mapper)),
      backend_kind_(backend_kind),
      runtime_(std::make_unique<Runtime>()) {}

StickerNode::~StickerNode() = default;

PortDesc StickerNode::input_desc(int index) const {
    (void)index;
    return desc_;
}

PortDesc StickerNode::output_desc(int index) const {
    (void)index;
    return desc_;
}

GpuWorkDesc StickerNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::Render;
    work.inputs = input_slots();
    work.outputs = {ResourceSlot{id_, 0}};
    work.params = signature_param_block(effect_.params.signature());
    work.required_caps = kGpuCapRender;
    return work;
}

void StickerNode::execute(FrameContext& context) {
    const FrameData* input = fetch_input(context, 0);
    if (input == nullptr) {
        context.record_error(ErrorCategory::Frame, base::ErrorCode::kInvalidArgument,
                             "sticker input is missing", id_);
        return;
    }
    FrameData output = *input;
    output.desc = desc_;
    const FrameNumber timeline_frame = mapper_.map(context.frame);
    if (!effect_.active_at(timeline_frame, clip_range_)) {
        store_output(context, std::move(output));
        return;
    }
    if (!runtime_->renderer.has_value()) {
        auto created = StickerRenderer::create(backend_kind_);
        if (!created.ok()) {
            context.record_error(ErrorCategory::Frame, created.status().code(),
                                 created.status().message(), id_);
            return;
        }
        runtime_->renderer.emplace(std::move(created).value());
    }
    StickerParams params;
    params.x = effect_.params.evaluate_number("x", timeline_frame, 0.5F);
    params.y = effect_.params.evaluate_number("y", timeline_frame, 0.5F);
    params.scale = effect_.params.evaluate_number("scale", timeline_frame, 0.3F);
    params.opacity = effect_.params.evaluate_number("opacity", timeline_frame, 1.0F);
    if (const auto color = effect_.params.constants.find("color");
        color != effect_.params.constants.end()) {
        if (const auto* text = std::get_if<std::string>(&color->second); text != nullptr) {
            params.color = *text;
        }
    }
    const base::Status rendered = runtime_->renderer->render(*input, params, output);
    if (!rendered.ok()) {
        context.record_error(ErrorCategory::Frame, rendered.code(), rendered.message(), id_);
        return;
    }
    output.desc = desc_;
    ContentHasher hasher;
    hasher.add_u64(input->content_signature.hi);
    hasher.add_u64(input->content_signature.lo);
    hasher.add_u64(effect_.params.signature().hi);
    hasher.add_u64(effect_.params.signature().lo);
    hasher.add_i64(timeline_frame);
    output.content_signature = hasher.finish();
    store_output(context, std::move(output));
}

ContentSignature StickerNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string("sticker_node");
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
