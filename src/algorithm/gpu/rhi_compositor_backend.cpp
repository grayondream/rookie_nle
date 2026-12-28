#include "algorithm/gpu/rhi_compositor_backend.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "algorithm/gpu/rhi_gpu_runtime.h"

namespace rookie::nle {
namespace {

constexpr std::uint32_t kThreadsPerGroup = 64;

enum class CompositeMode : std::uint32_t {
    CopyBottom = 0,
    ScaleTop = 1,
    CopyTop = 2,
    Blend = 3,
};

struct CompositorPushConstants {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t mode;
    float opacity;
};

static_assert(sizeof(CompositorPushConstants) == kRhiCompositorPushConstantBytes,
              "push constant layout must match compositor.hlsl");
static_assert(offsetof(CompositorPushConstants, opacity) == 12,
              "push constant opacity offset must match compositor.hlsl");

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

base::Status dispatch_composite(RhiGpuRuntime& runtime,
                                const CompositorPushConstants& constants,
                                const std::uint8_t* bottom, const std::uint8_t* top,
                                std::uint8_t* out, std::size_t required_bytes,
                                std::size_t pixel_count) {
    RhiComputeRequest compute;
    compute.shader_name = "compositor.hlsl";
    compute.push_constant_size = sizeof(constants);
    compute.push_constants = &constants;
    compute.inputs.push_back(RhiBufferView{bottom, required_bytes});
    compute.inputs.push_back(RhiBufferView{top, required_bytes});
    compute.output = out;
    compute.output_size = required_bytes;
    compute.group_count_x =
        (static_cast<std::uint32_t>(pixel_count) + kThreadsPerGroup - 1U) /
        kThreadsPerGroup;
    compute.group_count_y = 1;
    compute.group_count_z = 1;
    return runtime.dispatch(compute);
}

}  // namespace

base::Status RhiCompositorBackend::composite(const CompositorRequest& request,
                                             FrameData& output) {
    bool has_layer = false;
    for (const CompositorLayer& layer : request.layers) {
        if (layer.input != nullptr) {
            has_layer = true;
            break;
        }
    }
    if (!has_layer) {
        output = make_black_frame(request.output_desc);
        return base::Status::success();
    }
    const PortDesc& output_desc = request.output_desc;
    if (output_desc.format != PixelFormat::RGBA8Unorm ||
        !output_desc.resolution.valid()) {
        return base::Status::error(
            base::ErrorCode::kNotSupported,
            "RHI compositor requires a valid RGBA8 output description");
    }
    const std::uint32_t width = static_cast<std::uint32_t>(output_desc.resolution.width);
    const std::uint32_t height =
        static_cast<std::uint32_t>(output_desc.resolution.height);
    const std::size_t pixel_count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    const std::size_t required_bytes = pixel_count * 4U;
    for (const CompositorLayer& layer : request.layers) {
        if (layer.input != nullptr && layer.input->bytes.size() < required_bytes) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "compositor layer frame is incomplete");
        }
    }
    auto runtime = gpu_runtime();
    if (!runtime.ok()) {
        return runtime.status();
    }

    std::vector<std::uint8_t> accumulator(required_bytes, 0);
    FrameData metadata;
    bool has_frame = false;
    bool transparent = true;
    for (const CompositorLayer& layer : request.layers) {
        if (layer.input == nullptr) {
            continue;
        }
        const float opacity = layer.opacity;
        CompositeMode mode = CompositeMode::Blend;
        if (!has_frame) {
            has_frame = true;
            if (opacity >= 1.0F) {
                mode = CompositeMode::CopyTop;
                metadata = *layer.input;
                transparent = layer.input->transparent;
            } else if (layer.input->transparent) {
                mode = CompositeMode::CopyBottom;
                metadata = make_black_frame(output_desc);
                transparent = true;
            } else {
                mode = CompositeMode::ScaleTop;
                metadata = *layer.input;
                transparent = false;
            }
        } else if (layer.input->transparent) {
            mode = CompositeMode::CopyBottom;
        } else if (transparent) {
            if (opacity >= 1.0F) {
                mode = CompositeMode::CopyTop;
            } else {
                mode = CompositeMode::ScaleTop;
            }
            metadata = *layer.input;
            transparent = false;
        } else {
            mode = CompositeMode::Blend;
            transparent = false;
        }
        CompositorPushConstants constants{};
        constants.width = width;
        constants.height = height;
        constants.mode = static_cast<std::uint32_t>(mode);
        constants.opacity = opacity;
        std::vector<std::uint8_t> next(required_bytes, 0);
        const base::Status dispatched = dispatch_composite(
            *runtime.value(), constants, accumulator.data(), layer.input->bytes.data(),
            next.data(), required_bytes, pixel_count);
        if (!dispatched.ok()) {
            return dispatched;
        }
        accumulator.swap(next);
    }
    output = std::move(metadata);
    output.desc = output_desc;
    output.bytes = std::move(accumulator);
    output.transparent = transparent;
    return base::Status::success();
}

}  // namespace rookie::nle
