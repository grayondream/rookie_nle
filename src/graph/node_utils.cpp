#include "graph/node_utils.h"

#include <algorithm>

namespace rookie::nle {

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
            if (source_index + 3 < input.bytes.size() &&
                target_index + 3 < result.bytes.size()) {
                for (std::size_t channel = 0; channel < 4; ++channel) {
                    result.bytes[target_index + channel] =
                        input.bytes[source_index + channel];
                }
            }
        }
    }
    return result;
}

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

}  // namespace rookie::nle
