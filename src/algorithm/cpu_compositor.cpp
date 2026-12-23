#include "algorithm/cpu_compositor.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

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

FrameData make_black_frame(const PortDesc& desc) {
    FrameData data;
    data.desc = desc;
    data.bytes.assign(frame_byte_size(desc), 0);
    data.transparent = true;
    return data;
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

}  // namespace

base::Status CPUCompositorBackend::composite(const CompositorRequest& request,
                                             FrameData& output) {
    bool has_frame = false;
    FrameData accumulator;
    for (const CompositorLayer& layer : request.layers) {
        if (layer.input == nullptr) {
            continue;
        }
        if (!has_frame) {
            accumulator = *layer.input;
            if (layer.opacity < 1.0F) {
                accumulator = blend_frames(make_black_frame(request.output_desc),
                                           accumulator, layer.opacity);
            }
            has_frame = true;
        } else {
            accumulator = blend_frames(accumulator, *layer.input, layer.opacity);
        }
    }
    if (!has_frame) {
        accumulator = make_black_frame(request.output_desc);
    }
    accumulator.desc = request.output_desc;
    output = std::move(accumulator);
    return base::Status::success();
}

base::Status CPUTransitionRendererBackend::render(const TransitionRequest& request,
                                                  FrameData& output) {
    if (request.previous == nullptr || request.next == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "transition inputs are missing");
    }
    output = blend_transition(*request.previous, *request.next, request.kind, request.progress);
    return base::Status::success();
}

}  // namespace rookie::nle
