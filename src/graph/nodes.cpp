#include "graph/nodes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "media/video_decoder.h"
#include "media/video_encoder.h"

namespace rookie::nle {
namespace {

std::uint8_t clamp_channel(float value) {
    if (value <= 0.0F) {
        return 0;
    }
    if (value >= 255.0F) {
        return 255;
    }
    return static_cast<std::uint8_t>(value);
}

ParamBlock signature_param_block(const ContentSignature& signature) {
    ParamBlock block;
    block.bytes.resize(16);
    for (std::size_t index = 0; index < 8; ++index) {
        block.bytes[index] = static_cast<std::uint8_t>(signature.hi >> (index * 8));
        block.bytes[8 + index] = static_cast<std::uint8_t>(signature.lo >> (index * 8));
    }
    return block;
}

FrameData make_black_frame(const PortDesc& desc) {
    FrameData data;
    data.desc = desc;
    data.bytes.assign(frame_byte_size(desc), 0);
    data.transparent = true;
    return data;
}

FrameNumber clamp_frame(FrameNumber frame, const FrameRange& range) {
    if (range.empty()) {
        return frame;
    }
    const FrameNumber last = range.end() - 1;
    if (frame < range.start) {
        return range.start;
    }
    if (frame > last) {
        return last;
    }
    return frame;
}

void hash_port_desc(ContentHasher& hasher, const PortDesc& desc) {
    hasher.add_u64(static_cast<std::uint64_t>(desc.media));
    hasher.add_u64(static_cast<std::uint64_t>(desc.format));
    hasher.add_i64(desc.resolution.width);
    hasher.add_i64(desc.resolution.height);
    hasher.add_i64(desc.timebase.rate.num);
    hasher.add_i64(desc.timebase.rate.den);
}

FrameData blend_frames(const FrameData& bottom, const FrameData& top, float opacity) {
    if (top.transparent) {
        return bottom;
    }
    if (bottom.transparent) {
        if (opacity >= 1.0F) {
            return top;
        }
        FrameData scaled = top;
        for (std::uint8_t& byte : scaled.bytes) {
            byte = clamp_channel(static_cast<float>(byte) * opacity);
        }
        return scaled;
    }
    FrameData result = bottom;
    const std::size_t size = std::min(bottom.bytes.size(), top.bytes.size());
    for (std::size_t index = 0; index + 3 < size; index += 4) {
        const float top_alpha =
            opacity * static_cast<float>(top.bytes[index + 3]) / 255.0F;
        const float bottom_alpha =
            static_cast<float>(bottom.bytes[index + 3]) / 255.0F;
        const float out_alpha = top_alpha + bottom_alpha * (1.0F - top_alpha);
        if (out_alpha <= 0.0F) {
            result.bytes[index] = 0;
            result.bytes[index + 1] = 0;
            result.bytes[index + 2] = 0;
            result.bytes[index + 3] = 0;
            continue;
        }
        for (std::size_t channel = 0; channel < 3; ++channel) {
            const float blended =
                static_cast<float>(top.bytes[index + channel]) * top_alpha +
                static_cast<float>(bottom.bytes[index + channel]) * bottom_alpha *
                    (1.0F - top_alpha);
            result.bytes[index + channel] = clamp_channel(blended / out_alpha);
        }
        result.bytes[index + 3] = clamp_channel(out_alpha * 255.0F);
    }
    return result;
}

FrameData blend_transition(const FrameData& previous, const FrameData& next, TransKind kind,
                           float progress) {
    const float p = std::clamp(progress, 0.0F, 1.0F);
    if (previous.transparent && next.transparent) {
        return previous;
    }
    if (previous.transparent) {
        return next;
    }
    if (next.transparent) {
        return previous;
    }
    FrameData result = previous;
    const std::size_t size = std::min(previous.bytes.size(), next.bytes.size());
    switch (kind) {
        case TransKind::CrossDissolve:
        case TransKind::Custom: {
            for (std::size_t index = 0; index < size; ++index) {
                const float value = static_cast<float>(previous.bytes[index]) * (1.0F - p) +
                                    static_cast<float>(next.bytes[index]) * p;
                result.bytes[index] = clamp_channel(value);
            }
            break;
        }
        case TransKind::Wipe: {
            const int width = std::max(1, previous.desc.resolution.width);
            for (std::size_t index = 0; index < size; ++index) {
                const std::size_t pixel = index / 4;
                const int x = static_cast<int>(pixel % static_cast<std::size_t>(width));
                const bool use_next =
                    static_cast<float>(x) < p * static_cast<float>(width);
                result.bytes[index] = use_next ? next.bytes[index] : previous.bytes[index];
            }
            break;
        }
        case TransKind::DipToBlack: {
            const float factor = p < 0.5F ? 1.0F - 2.0F * p : 2.0F * p - 1.0F;
            const FrameData& source = p < 0.5F ? previous : next;
            const std::size_t source_size = p < 0.5F ? size : std::min(size, next.bytes.size());
            for (std::size_t index = 0; index < source_size; ++index) {
                result.bytes[index] =
                    clamp_channel(static_cast<float>(source.bytes[index]) * factor);
            }
            break;
        }
    }
    result.transparent = false;
    return result;
}

bool same_rgba_layout(const PortDesc& desc) {
    return desc.format == PixelFormat::RGBA8Unorm && desc.resolution.valid();
}

FrameData scale_nearest(const FrameData& input, const Resolution& target) {
    FrameData result = input;
    result.desc.resolution = target;
    result.bytes.assign(static_cast<std::size_t>(target.width) *
                            static_cast<std::size_t>(target.height) * 4,
                        0);
    const int src_width = input.desc.resolution.width;
    const int src_height = input.desc.resolution.height;
    if (src_width <= 0 || src_height <= 0) {
        return result;
    }
    for (int y = 0; y < target.height; ++y) {
        const int source_y = static_cast<int>((static_cast<std::int64_t>(y) * src_height) /
                                              target.height);
        for (int x = 0; x < target.width; ++x) {
            const int source_x = static_cast<int>((static_cast<std::int64_t>(x) * src_width) /
                                                  target.width);
            const std::size_t source_index =
                (static_cast<std::size_t>(source_y) * static_cast<std::size_t>(src_width) +
                 static_cast<std::size_t>(source_x)) *
                4;
            const std::size_t target_index =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(target.width) +
                 static_cast<std::size_t>(x)) *
                4;
            if (source_index + 3 < input.bytes.size() && target_index + 3 < result.bytes.size()) {
                for (std::size_t channel = 0; channel < 4; ++channel) {
                    result.bytes[target_index + channel] =
                        input.bytes[source_index + channel];
                }
            }
        }
    }
    return result;
}

bool is_model_effect(EffectType type) {
    return type == EffectType::ModelSegmentation || type == EffectType::ModelGeneric;
}

}  // namespace

struct DecoderNode::Runtime {
    std::mutex mutex{};
    std::optional<VideoDecoder> decoder{};
    std::optional<FrameData> last_frame{};
    FrameNumber next_frame{0};
    bool unavailable{false};
};

struct EncoderNode::Runtime {
    std::mutex mutex{};
    std::optional<VideoEncoder> encoder{};
};

std::size_t frame_byte_size(const PortDesc& desc) noexcept {
    if (!desc.resolution.valid()) {
        return 0;
    }
    const std::size_t pixels = static_cast<std::size_t>(desc.resolution.width) *
                               static_cast<std::size_t>(desc.resolution.height);
    switch (desc.format) {
        case PixelFormat::RGBA8Unorm:
            return pixels * 4;
        case PixelFormat::RGBA16Float:
            return pixels * 8;
        case PixelFormat::NV12:
        case PixelFormat::YUV420P:
            return pixels * 3 / 2;
        case PixelFormat::Float32:
            return pixels * 4;
        case PixelFormat::Unknown:
            return 0;
    }
    return 0;
}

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

DecoderNode::DecoderNode(NodeId id, MediaRef media, PortDesc output_desc)
    : NodeBase(id, 1),
      media_(std::move(media)),
      output_desc_(output_desc),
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
        auto opened = VideoDecoder::open(media_.path, options);
        if (!opened.ok()) {
            runtime_->unavailable = true;
            store_output(context, *input);
            return;
        }
        runtime_->decoder.emplace(std::move(opened).value());
        runtime_->next_frame = 0;
        runtime_->last_frame.reset();
    }

    const FrameNumber source_frame = input->source_frame;
    if (runtime_->last_frame.has_value() &&
        runtime_->last_frame->source_frame == source_frame) {
        store_output(context, *runtime_->last_frame);
        return;
    }

    std::optional<FrameData> decoded;
    if (source_frame == runtime_->next_frame) {
        auto frame = runtime_->decoder->decode_next();
        if (frame.ok() && frame.value().has_value()) {
            decoded = std::move(*frame.value());
            runtime_->next_frame = source_frame + 1;
        }
    } else {
        const auto seek = runtime_->decoder->seek(source_frame);
        if (seek.ok()) {
            auto frame = runtime_->decoder->decode_next();
            if (frame.ok() && frame.value().has_value()) {
                decoded = std::move(*frame.value());
                runtime_->next_frame = source_frame + 1;
            }
        }
    }
    if (!decoded.has_value()) {
        // Placeholder or undecodable media stays on the source node's deterministic fallback.
        store_output(context, *input);
        return;
    }
    decoded->desc = output_desc_;
    decoded->source_frame = source_frame;
    runtime_->last_frame = *decoded;
    store_output(context, std::move(*decoded));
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

EffectNode::EffectNode(NodeId id, Effect effect, FrameRange clip_range, PortDesc desc,
                       FrameMapper mapper)
    : NodeBase(id, 1),
      effect_(std::move(effect)),
      clip_range_(clip_range),
      desc_(desc),
      mapper_(std::move(mapper)) {}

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
    if (output.bytes.size() < 4) {
        store_output(context, std::move(output));
        return;
    }

    switch (effect_.type) {
        case EffectType::Brightness: {
            const float delta = effect_.params.evaluate_number("brightness", timeline_frame, 0.0F) *
                                255.0F;
            for (std::size_t index = 0; index + 3 < output.bytes.size(); index += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    output.bytes[index + channel] =
                        clamp_channel(static_cast<float>(output.bytes[index + channel]) + delta);
                }
            }
            break;
        }
        case EffectType::Contrast: {
            const float factor =
                effect_.params.evaluate_number("contrast", timeline_frame, 1.0F);
            for (std::size_t index = 0; index + 3 < output.bytes.size(); index += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    const float value = static_cast<float>(output.bytes[index + channel]);
                    output.bytes[index + channel] =
                        clamp_channel((value - 128.0F) * factor + 128.0F);
                }
            }
            break;
        }
        case EffectType::Invert: {
            const float amount = std::clamp(
                effect_.params.evaluate_number("amount", timeline_frame, 1.0F), 0.0F, 1.0F);
            for (std::size_t index = 0; index + 3 < output.bytes.size(); index += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    const float value = static_cast<float>(output.bytes[index + channel]);
                    output.bytes[index + channel] =
                        clamp_channel(value * (1.0F - amount) + (255.0F - value) * amount);
                }
            }
            break;
        }
        case EffectType::Saturation: {
            const float factor =
                effect_.params.evaluate_number("saturation", timeline_frame, 1.0F);
            for (std::size_t index = 0; index + 3 < output.bytes.size(); index += 4) {
                const float red = static_cast<float>(output.bytes[index]);
                const float green = static_cast<float>(output.bytes[index + 1]);
                const float blue = static_cast<float>(output.bytes[index + 2]);
                const float gray = 0.299F * red + 0.587F * green + 0.114F * blue;
                output.bytes[index] = clamp_channel(gray + (red - gray) * factor);
                output.bytes[index + 1] = clamp_channel(gray + (green - gray) * factor);
                output.bytes[index + 2] = clamp_channel(gray + (blue - gray) * factor);
            }
            break;
        }
        case EffectType::Blur: {
            if (!same_rgba_layout(desc_)) {
                break;
            }
            const int width = desc_.resolution.width;
            const int height = desc_.resolution.height;
            const std::vector<std::uint8_t> source = output.bytes;
            auto sample = [&source, width, height](int x, int y, int channel) {
                const int cx = std::clamp(x, 0, width - 1);
                const int cy = std::clamp(y, 0, height - 1);
                return static_cast<unsigned int>(
                    source[(static_cast<std::size_t>(cy) * static_cast<std::size_t>(width) +
                            static_cast<std::size_t>(cx)) *
                               4 +
                           static_cast<std::size_t>(channel)]);
            };
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const std::size_t index =
                        (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                         static_cast<std::size_t>(x)) *
                        4;
                    for (int channel = 0; channel < 3; ++channel) {
                        unsigned int sum = 0;
                        for (int dy = -1; dy <= 1; ++dy) {
                            for (int dx = -1; dx <= 1; ++dx) {
                                sum += sample(x + dx, y + dy, channel);
                            }
                        }
                        output.bytes[index + static_cast<std::size_t>(channel)] =
                            static_cast<std::uint8_t>(sum / 9U);
                    }
                }
            }
            break;
        }
        case EffectType::Scale:
        case EffectType::ColorConvert:
            break;
        case EffectType::ModelSegmentation:
        case EffectType::ModelGeneric:
        case EffectType::Custom:
            context.record_error(ErrorCategory::Frame, base::ErrorCode::kNotSupported,
                                 "effect type is not supported by the built-in node", id_);
            return;
    }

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

CompositeNode::CompositeNode(NodeId id, PortDesc output_desc, FrameMapper mapper, int input_count)
    : NodeBase(id, input_count > 0 ? input_count : 0),
      output_desc_(output_desc),
      mapper_(std::move(mapper)) {
    layers_.resize(static_cast<std::size_t>(input_count > 0 ? input_count : 0));
}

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
        const float progress =
            static_cast<float>(local_frame - transition.mix_range.start) /
            static_cast<float>(transition.mix_range.duration);
        FrameData output = blend_transition(*previous, *next, transition.kind, progress);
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

    bool has_frame = false;
    FrameData accumulator;
    for (int port = 0; port < input_count(); ++port) {
        const FrameData* input = fetch_input(context, port);
        if (input == nullptr) {
            continue;
        }
        const CompositeLayer& layer = layers_[static_cast<std::size_t>(port)];
        if (!layer.active_range.empty() && !layer.active_range.contains(local_frame)) {
            continue;
        }
        if (!has_frame) {
            accumulator = *input;
            if (layer.opacity < 1.0F) {
                accumulator = blend_frames(make_black_frame(output_desc_), accumulator,
                                          layer.opacity);
            }
            has_frame = true;
        } else {
            accumulator = blend_frames(accumulator, *input, layer.opacity);
        }
    }
    if (!has_frame) {
        accumulator = make_black_frame(output_desc_);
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
