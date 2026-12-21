#include "graph/convert_node.h"

#include <cstdint>
#include <utility>

#include "graph/node_utils.h"

namespace rookie::nle {

ConvertNode::ConvertNode(NodeId id, PortDesc input_desc, PortDesc output_desc,
                         ConvertReason reason)
    : NodeBase(id, 1),
      input_desc_(input_desc),
      output_desc_(output_desc),
      reason_(reason) {}

PortDesc ConvertNode::input_desc(int index) const {
    (void)index;
    return input_desc_;
}

PortDesc ConvertNode::output_desc(int index) const {
    (void)index;
    return output_desc_;
}

GpuWorkDesc ConvertNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::Render;
    work.inputs = input_slots();
    work.outputs = {ResourceSlot{id_, 0}};
    work.params = signature_param_block(content_signature());
    work.required_caps = kGpuCapRender;
    return work;
}

void ConvertNode::execute(FrameContext& context) {
    const FrameData* input = fetch_input(context, 0);
    if (input == nullptr) {
        context.record_error(ErrorCategory::Frame, base::ErrorCode::kInvalidArgument,
                             "convert input is missing", id_);
        return;
    }
    FrameData output = *input;
    if ((reason_ == ConvertReason::Scale || reason_ == ConvertReason::Combined) &&
        same_rgba_layout(input->desc) && same_rgba_layout(output_desc_) &&
        input->desc.resolution != output_desc_.resolution) {
        output = scale_nearest(*input, output_desc_.resolution);
    }
    output.desc = output_desc_;
    if (output.bytes.size() > frame_byte_size(output_desc_)) {
        output.bytes.resize(frame_byte_size(output_desc_));
    } else if (output.bytes.size() < frame_byte_size(output_desc_)) {
        output.bytes.resize(frame_byte_size(output_desc_), 0);
    }
    ContentHasher hasher;
    hasher.add_u64(input->content_signature.hi);
    hasher.add_u64(input->content_signature.lo);
    hash_port_desc(hasher, output_desc_);
    hasher.add_u64(static_cast<std::uint64_t>(reason_));
    output.content_signature = hasher.finish();
    store_output(context, std::move(output));
}

ContentSignature ConvertNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string("convert_node");
    hasher.add_u64(static_cast<std::uint64_t>(reason_));
    hash_port_desc(hasher, input_desc_);
    hash_port_desc(hasher, output_desc_);
    return hasher.finish();
}

}  // namespace rookie::nle
