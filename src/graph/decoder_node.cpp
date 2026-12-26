#include "graph/decoder_node.h"

#include <mutex>
#include <optional>
#include <utility>

#include "graph/node_utils.h"
#include "media/media_validation.h"
#include "media/video_decoder.h"

namespace rookie::nle {

struct DecoderNode::Runtime {
    std::mutex mutex{};
    std::optional<VideoDecoder> decoder{};
    bool unavailable{false};
};

DecoderNode::DecoderNode(NodeId id, MediaRef media, PortDesc output_desc,
                         std::filesystem::path media_root)
    : NodeBase(id, 1),
      media_(std::move(media)),
      output_desc_(output_desc),
      media_root_(std::move(media_root)),
      runtime_(std::make_unique<Runtime>()) {}

DecoderNode::~DecoderNode() = default;

PortDesc DecoderNode::input_desc(int index) const {
    (void)index;
    return output_desc_;
}

PortDesc DecoderNode::output_desc(int index) const {
    (void)index;
    return output_desc_;
}

GpuWorkDesc DecoderNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::DecodeUpload;
    for (const ResourceSlot& slot : input_slots()) {
        if (!slot.is_nil()) {
            work.inputs.push_back(slot);
        }
    }
    work.outputs = {ResourceSlot{id_, 0}};
    work.params = signature_param_block(content_signature());
    work.required_caps = kGpuCapHardwareDecode;
    return work;
}

void DecoderNode::execute(FrameContext& context) {
    const FrameData* input = fetch_input(context, 0);
    if (input == nullptr) {
        context.record_error(ErrorCategory::Frame, base::ErrorCode::kInvalidArgument,
                             "decoder input is missing", id_);
        return;
    }
    if (media_.offline || output_desc_.format != PixelFormat::RGBA8Unorm ||
        !output_desc_.resolution.valid()) {
        store_output(context, *input);
        return;
    }
    const std::lock_guard<std::mutex> lock(runtime_->mutex);
    if (runtime_->unavailable) {
        store_output(context, *input);
        return;
    }
    if (!runtime_->decoder.has_value()) {
        VideoDecodeOptions options;
        options.stream_index = media_.stream_index;
        options.target_resolution = output_desc_.resolution;
        options.target_format = PixelFormat::RGBA8Unorm;
        const std::filesystem::path media_path =
            media_root_.empty() ? std::filesystem::path{media_.path}
                                : resolve_project_path(media_.path, media_root_);
        auto opened = VideoDecoder::open(media_path, options);
        if (!opened.ok()) {
            runtime_->unavailable = true;
            store_output(context, *input);
            return;
        }
        runtime_->decoder.emplace(std::move(opened).value());
    }

    const FrameNumber source_frame = input->source_frame;
    auto decoded = runtime_->decoder->decode_frame(source_frame);
    if (!decoded.ok()) {
        // Placeholder or undecodable media stays on the source node's deterministic fallback.
        store_output(context, *input);
        return;
    }
    FrameData frame = std::move(decoded).value();
    frame.desc = output_desc_;
    frame.source_frame = source_frame;
    store_output(context, std::move(frame));
}

ContentSignature DecoderNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string("decoder_node");
    hasher.add_string(media_.path);
    hasher.add_i64(media_.stream_index);
    hasher.add_u64(media_.file_size);
    hasher.add_u64(media_.hash_prefix);
    hasher.add_bool(media_.offline);
    hash_port_desc(hasher, output_desc_);
    return hasher.finish();
}

}  // namespace rookie::nle
