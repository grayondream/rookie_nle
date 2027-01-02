#include "graph/render_node_adapter.h"

#include <utility>
#include <vector>

namespace rookie::nle {

RenderNodeAdapter::RenderNodeAdapter(NodeId id, std::unique_ptr<RenderNode> render,
                                     NodeType node_type, std::string type_id,
                                     std::uint32_t type_version, std::vector<PortDesc> input_descs,
                                     PortDesc output_desc, GpuWorkDesc work)
    : NodeBase(id, static_cast<int>(input_descs.size())),
      render_(std::move(render)),
      node_type_(node_type),
      type_id_(std::move(type_id)),
      type_version_(type_version),
      input_descs_(std::move(input_descs)),
      output_desc_(output_desc),
      work_(std::move(work)) {}

PortDesc RenderNodeAdapter::input_desc(int index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= input_descs_.size()) {
        return output_desc_;
    }
    return input_descs_[static_cast<std::size_t>(index)];
}

PortDesc RenderNodeAdapter::output_desc(int index) const {
    (void)index;
    return output_desc_;
}

GpuWorkDesc RenderNodeAdapter::gpu_work() const {
    GpuWorkDesc work = work_;
    if (work.inputs.empty()) {
        work.inputs = input_slots();
    }
    if (work.outputs.empty()) {
        work.outputs = {ResourceSlot{id_, 0}};
    }
    return work;
}

void RenderNodeAdapter::execute(FrameContext& context) {
    if (render_ == nullptr) {
        context.record_error(ErrorCategory::Fatal, base::ErrorCode::kInternal,
                             "render node is not prepared", id_);
        return;
    }
    RenderBatchContext batch;
    batch.range = FrameRange{context.frame, 1};
    batch.mode = context.mode;
    batch.report = context.report;
    batch.cancelled = [&context]() { return context.cancelled; };
    batch.inputs.resize(static_cast<std::size_t>(input_count()));
    for (int port = 0; port < input_count(); ++port) {
        const FrameData* input = fetch_input(context, port);
        if (input != nullptr) {
            batch.inputs[static_cast<std::size_t>(port)].push_back(*input);
        }
    }
    batch.outputs.resize(1);
    const base::Status status = render_->render_batch(batch);
    if (!status.ok()) {
        context.record_error(ErrorCategory::Frame, status.code(), status.message(), id_);
        return;
    }
    if (!batch.outputs[0].empty()) {
        FrameData output = std::move(batch.outputs[0][0]);
        if (output.desc.resolution.width <= 0 || output.desc.resolution.height <= 0) {
            output.desc = output_desc_;
        }
        context.set_output(ResourceSlot{id_, 0}, std::move(output));
    }
}

ContentSignature RenderNodeAdapter::content_signature() const {
    if (render_ == nullptr) {
        return {};
    }
    return render_->content_signature();
}

}  // namespace rookie::nle
