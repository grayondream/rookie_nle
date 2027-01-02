#include "plugin/plugin_render_node.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "graph/node_utils.h"

namespace rookie::nle {

PluginRenderNode::PluginRenderNode(std::string type_id, std::uint32_t type_version,
                                   RookieRenderOpsC ops)
    : type_id_(std::move(type_id)), type_version_(type_version), ops_(ops) {}

PluginRenderNode::~PluginRenderNode() {
    if (handle_ != nullptr && ops_.destroy != nullptr) {
        ops_.destroy(handle_);
        handle_ = nullptr;
    }
}

base::Status PluginRenderNode::prepare(const RenderPrepareContext& context) {
    prepare_context_ = context;
    if (handle_ == nullptr && ops_.create != nullptr) {
        handle_ = ops_.create();
        if (handle_ == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "plugin render create failed for " + type_id_);
        }
    }
    if (ops_.prepare != nullptr) {
        const std::int32_t code = ops_.prepare(handle_, type_id_.c_str(), type_version_);
        if (code != 0) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "plugin render prepare failed for " + type_id_);
        }
    }
    return base::Status::success();
}

base::Status PluginRenderNode::render_batch(RenderBatchContext& context) {
    const std::size_t frames = static_cast<std::size_t>(context.range.duration);
    const std::size_t input_count = context.inputs.size();
    std::vector<std::vector<RookieRenderFrameC>> input_frames(input_count);
    std::vector<std::uint32_t> input_counts(input_count, 0);
    const std::uint64_t frame_bytes = frame_byte_size(prepare_context_.output_desc);
    for (std::size_t port = 0; port < input_count; ++port) {
        input_frames[port].resize(frames);
        const std::vector<FrameData>& source = context.inputs[port];
        for (std::size_t offset = 0; offset < frames; ++offset) {
            RookieRenderFrameC& frame = input_frames[port][offset];
            if (offset < source.size()) {
                const FrameData& data = source[offset];
                frame.data = const_cast<std::uint8_t*>(data.bytes.data());
                frame.byte_size = data.bytes.size();
                frame.source_frame = data.source_frame;
                frame.width = static_cast<std::uint32_t>(data.desc.resolution.width);
                frame.height = static_cast<std::uint32_t>(data.desc.resolution.height);
                frame.pixel_format = static_cast<std::uint32_t>(data.desc.format);
                frame.transparent = data.transparent ? 1 : 0;
                input_counts[port] = static_cast<std::uint32_t>(offset + 1);
            }
        }
    }

    std::vector<RookieRenderFrameC> output_frames(frames);
    std::vector<std::vector<std::uint8_t>> output_bytes(frames);
    for (std::size_t offset = 0; offset < frames; ++offset) {
        output_bytes[offset].assign(frame_bytes, 0);
        RookieRenderFrameC& frame = output_frames[offset];
        frame.data = output_bytes[offset].data();
        frame.byte_size = output_bytes[offset].size();
        frame.source_frame = context.range.start + static_cast<FrameNumber>(offset);
        frame.width = static_cast<std::uint32_t>(prepare_context_.output_desc.resolution.width);
        frame.height = static_cast<std::uint32_t>(prepare_context_.output_desc.resolution.height);
        frame.pixel_format = static_cast<std::uint32_t>(prepare_context_.output_desc.format);
    }

    RookieRenderBatchC batch{};
    batch.range_start = context.range.start;
    batch.range_duration = context.range.duration;
    batch.mode = context.mode == RenderMode::Export ? 1 : 0;
    std::vector<const RookieRenderFrameC*> input_port_ptrs;
    input_port_ptrs.reserve(input_count);
    for (std::size_t port = 0; port < input_count; ++port) {
        input_port_ptrs.push_back(input_frames[port].data());
    }
    RookieRenderFrameC* output_pointer = output_frames.data();
    std::uint32_t output_count = static_cast<std::uint32_t>(frames);
    batch.input_count = static_cast<std::uint32_t>(input_count);
    batch.inputs = input_port_ptrs.data();
    batch.input_frame_counts = input_counts.data();
    batch.output_count = 1;
    batch.outputs = &output_pointer;
    batch.output_frame_counts = &output_count;
    const std::int32_t code = ops_.render_batch(handle_, &batch);
    if (code != 0) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "plugin render_batch failed for " + type_id_);
    }
    context.outputs.resize(1);
    context.outputs[0].resize(frames);
    for (std::size_t offset = 0; offset < frames; ++offset) {
        FrameData frame;
        frame.desc = prepare_context_.output_desc;
        frame.source_frame = output_frames[offset].source_frame;
        frame.transparent = output_frames[offset].transparent != 0;
        frame.bytes = std::move(output_bytes[offset]);
        frame.content_signature = content_signature();
        context.outputs[0][offset] = std::move(frame);
    }
    return base::Status::success();
}

ContentSignature PluginRenderNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string(type_id_);
    hasher.add_u64(type_version_);
    if (ops_.content_signature != nullptr && handle_ != nullptr) {
        hasher.add_u64(ops_.content_signature(handle_));
    }
    hash_port_desc(hasher, prepare_context_.output_desc);
    return hasher.finish();
}

GpuWorkDesc PluginRenderNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::Compute;
    work.required_caps = kGpuCapCompute;
    return work;
}

}  // namespace rookie::nle
