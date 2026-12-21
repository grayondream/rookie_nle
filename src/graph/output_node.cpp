#include "graph/output_node.h"

namespace rookie::nle {

OutputNode::OutputNode(NodeId id, OutputSpec spec) : NodeBase(id, 1), spec_(spec) {
    desc_ = PortDesc{spec_.media, spec_.pixel_format, spec_.resolution,
                     Timebase{spec_.frame_rate}};
}

PortDesc OutputNode::input_desc(int index) const {
    (void)index;
    return desc_;
}

PortDesc OutputNode::output_desc(int index) const {
    (void)index;
    return desc_;
}

GpuWorkDesc OutputNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::EncodeReadback;
    work.inputs = input_slots();
    work.required_caps = kGpuCapHardwareEncode;
    return work;
}

void OutputNode::execute(FrameContext& context) {
    const FrameData* input = fetch_input(context, 0);
    if (input == nullptr) {
        context.record_error(ErrorCategory::Frame, base::ErrorCode::kInvalidArgument,
                             "output input is missing", id_);
        return;
    }
    if (context.sink == nullptr) {
        context.record_error(ErrorCategory::Fatal, base::ErrorCode::kInternal,
                             "output sink is not configured", id_);
        return;
    }
    const base::Status status = context.sink->write(context.frame, *input, spec_);
    if (!status.ok()) {
        context.record_error(ErrorCategory::Fatal, status.code(), status.message(), id_);
    }
}

ContentSignature OutputNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string("output_node");
    hasher.add_i64(spec_.resolution.width);
    hasher.add_i64(spec_.resolution.height);
    hasher.add_u64(static_cast<std::uint64_t>(spec_.pixel_format));
    hasher.add_i64(spec_.frame_rate.num);
    hasher.add_i64(spec_.frame_rate.den);
    return hasher.finish();
}

}  // namespace rookie::nle
