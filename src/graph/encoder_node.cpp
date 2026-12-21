#include "graph/encoder_node.h"

#include <mutex>
#include <optional>
#include <utility>

#include "graph/node_utils.h"
#include "media/video_encoder.h"

namespace rookie::nle {

struct EncoderNode::Runtime {
    std::mutex mutex{};
    std::optional<VideoEncoder> encoder{};
};

EncoderNode::EncoderNode(NodeId id, OutputSpec spec, std::filesystem::path output_path,
                         VideoEncodeOptions options)
    : NodeBase(id, 1),
      spec_(spec),
      output_path_(std::move(output_path)),
      options_(std::move(options)),
      runtime_(std::make_unique<Runtime>()) {
    desc_ = PortDesc{spec_.media, spec_.pixel_format, spec_.resolution,
                     Timebase{spec_.frame_rate}};
    options_.resolution = spec_.resolution;
    options_.frame_rate = spec_.frame_rate;
    options_.input_format = spec_.pixel_format;
}

EncoderNode::~EncoderNode() = default;

PortDesc EncoderNode::input_desc(int index) const {
    (void)index;
    return desc_;
}

PortDesc EncoderNode::output_desc(int index) const {
    (void)index;
    return desc_;
}

GpuWorkDesc EncoderNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::EncodeReadback;
    for (const ResourceSlot& slot : input_slots()) {
        if (!slot.is_nil()) {
            work.inputs.push_back(slot);
        }
    }
    work.outputs = {ResourceSlot{id_, 0}};
    work.params = signature_param_block(content_signature());
    work.required_caps = kGpuCapHardwareEncode;
    return work;
}

void EncoderNode::execute(FrameContext& context) {
    const FrameData* input = fetch_input(context, 0);
    if (input == nullptr) {
        context.record_error(ErrorCategory::Frame, base::ErrorCode::kInvalidArgument,
                             "encoder input is missing", id_);
        return;
    }
    const std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (context.first_frame && runtime_->encoder.has_value()) {
        runtime_->encoder.reset();
    }
    if (!runtime_->encoder.has_value()) {
        auto opened = VideoEncoder::open(output_path_, options_);
        if (!opened.ok()) {
            context.record_error(ErrorCategory::Frame, opened.status().code(),
                                 opened.status().message(), id_);
            store_output(context, *input);
            return;
        }
        runtime_->encoder.emplace(std::move(opened).value());
    }
    const base::Status written = runtime_->encoder->write_frame(*input);
    if (!written.ok()) {
        context.record_error(ErrorCategory::Frame, written.code(), written.message(), id_);
    }
    if (context.final_frame) {
        const base::Status finished = runtime_->encoder->finish();
        if (!finished.ok()) {
            context.record_error(ErrorCategory::Frame, finished.code(), finished.message(), id_);
        }
        runtime_->encoder.reset();
    }
    store_output(context, *input);
}

base::Status EncoderNode::finish() {
    const std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (!runtime_->encoder.has_value()) {
        return base::Status::success();
    }
    const base::Status status = runtime_->encoder->finish();
    runtime_->encoder.reset();
    return status;
}

ContentSignature EncoderNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string("encoder_node");
    hasher.add_string(output_path_.generic_string());
    hasher.add_string(options_.codec);
    hasher.add_i64(options_.bitrate);
    hasher.add_i64(options_.gop_size);
    hash_port_desc(hasher, desc_);
    return hasher.finish();
}

}  // namespace rookie::nle
