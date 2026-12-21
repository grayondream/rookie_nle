#include "graph/clip_source_node.h"

#include <cstddef>
#include <cstdint>
#include <utility>

#include "graph/node_utils.h"

namespace rookie::nle {

ClipSourceNode::ClipSourceNode(NodeId id, Clip clip, FrameMapper mapper, ProxyMode proxy_mode)
    : NodeBase(id, 0),
      clip_(std::move(clip)),
      mapper_(std::move(mapper)),
      proxy_mode_(proxy_mode) {
    const MediaRef* media = clip_.media_source();
    if (media != nullptr) {
        output_desc_ = PortDesc{MediaType::Video, media->pixel_format, media->resolution,
                                Timebase{clip_.source_frame_rate}};
    } else {
        output_desc_ = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {64, 36},
                                Timebase{clip_.source_frame_rate}};
    }
    if (!output_desc_.resolution.valid()) {
        output_desc_.resolution = {1920, 1080};
    }
}

PortDesc ClipSourceNode::input_desc(int index) const {
    (void)index;
    return {};
}

PortDesc ClipSourceNode::output_desc(int index) const {
    (void)index;
    return output_desc_;
}

GpuWorkDesc ClipSourceNode::gpu_work() const {
    GpuWorkDesc work;
    work.kind = GpuWorkKind::DecodeUpload;
    work.outputs = {ResourceSlot{id_, 0}};
    work.required_caps = kGpuCapHardwareDecode;
    return work;
}

void ClipSourceNode::execute(FrameContext& context) {
    const MediaRef* media = clip_.media_source();
    if (media == nullptr) {
        context.record_error(ErrorCategory::Clip, base::ErrorCode::kInvalidArgument,
                             "clip source node has no media reference", id_);
        return;
    }
    FrameData data;
    data.desc = output_desc_;
    data.source_frame = clamp_frame(mapper_.map(context.frame), clip_.source_range);
    data.bytes.assign(frame_byte_size(output_desc_), 0);
    if (media->offline || clip_.flags.offline) {
        data.transparent = true;
        data.content_signature = hash_string("offline:" + media->path);
        store_output(context, std::move(data));
        return;
    }

    const ContentHasher seed_hasher = [&]() {
        ContentHasher hasher;
        hasher.add_string(media->path);
        hasher.add_i64(media->stream_index);
        hasher.add_i64(data.source_frame);
        return hasher;
    }();
    const ContentSignature seed_signature = seed_hasher.finish();
    const std::uint64_t seed = seed_signature.hi ^ seed_signature.lo;
    if (output_desc_.format == PixelFormat::RGBA8Unorm && output_desc_.resolution.valid()) {
        const int width = output_desc_.resolution.width;
        const int height = output_desc_.resolution.height;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const std::size_t index =
                    (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                     static_cast<std::size_t>(x)) *
                    4;
                data.bytes[index] =
                    static_cast<std::uint8_t>((x * 17 + y * 3 + (seed & 0xFF)) & 0xFF);
                data.bytes[index + 1] = static_cast<std::uint8_t>(
                    (x * 5 + y * 29 + ((seed >> 8) & 0xFF) + data.source_frame * 7) & 0xFF);
                data.bytes[index + 2] = static_cast<std::uint8_t>(
                    (x * 11 + y * 7 + ((seed >> 16) & 0xFF)) & 0xFF);
                data.bytes[index + 3] = 255;
            }
        }
    } else {
        for (std::size_t index = 0; index < data.bytes.size(); ++index) {
            data.bytes[index] =
                static_cast<std::uint8_t>((seed >> ((index % 8) * 8)) ^ (index * 31)) & 0xFF;
        }
    }
    ContentHasher hasher;
    hasher.add_u64(static_cast<std::uint64_t>(seed_signature.hi));
    hasher.add_u64(static_cast<std::uint64_t>(seed_signature.lo));
    hasher.add_u64(static_cast<std::uint64_t>(output_desc_.format));
    hasher.add_string(media->path);
    data.content_signature = hasher.finish();
    store_output(context, std::move(data));
}

ContentSignature ClipSourceNode::content_signature() const {
    ContentHasher hasher;
    hasher.add_string("clip_source");
    const MediaRef* media = clip_.media_source();
    if (media != nullptr) {
        hasher.add_string(media->path);
        hasher.add_i64(media->stream_index);
        hasher.add_u64(media->file_size);
        hasher.add_u64(media->hash_prefix);
        hasher.add_bool(media->offline);
    }
    hasher.add_i64(clip_.source_range.start);
    hasher.add_i64(clip_.source_range.duration);
    hasher.add_i64(clip_.source_frame_rate.num);
    hasher.add_i64(clip_.source_frame_rate.den);
    hasher.add_i64(clip_.speed.num);
    hasher.add_i64(clip_.speed.den);
    hasher.add_bool(clip_.flags.offline);
    hasher.add_u64(static_cast<std::uint64_t>(proxy_mode_));
    hasher.add_u64(mapper_.signature().hi);
    hasher.add_u64(mapper_.signature().lo);
    hash_port_desc(hasher, output_desc_);
    return hasher.finish();
}

std::optional<ResourceLease> ClipSourceNode::lease() const {
    const MediaRef* media = clip_.media_source();
    if (media == nullptr || media->offline || clip_.flags.offline) {
        return std::nullopt;
    }
    ResourceLease lease;
    lease.media = *media;
    lease.target_format = output_desc_.format;
    lease.target_resolution = output_desc_.resolution;
    lease.proxy_mode = proxy_mode_;
    lease.estimated_bytes = static_cast<std::uint64_t>(frame_byte_size(output_desc_)) * 3ULL;
    return lease;
}

}  // namespace rookie::nle
