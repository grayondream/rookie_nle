#include "algorithm/gpu/rhi_image_effect_backend.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

#include "algorithm/gpu/rhi_gpu_runtime.h"

namespace rookie::nle {
namespace {

constexpr std::uint32_t kThreadsPerGroup = 64;
constexpr float kDegreesToRadians = 0.017453292519943295F;

enum class EffectOp : std::uint32_t {
    Brightness = 0,
    Contrast = 1,
    Saturation = 2,
    Invert = 3,
    Blur = 4,
    Scale = 5,
    Rotate = 6,
    Grayscale = 7,
    Starlight = 8,
    ColorConvert = 9,
};

struct ImageEffectPushConstants {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t op;
    std::uint32_t seed;
    std::uint32_t frame;
    std::uint32_t pad0;
    std::uint32_t pad1;
    std::uint32_t pad2;
    float p0;
    float p1;
    float p2;
    float p3;
    float p4;
    float p5;
    float p6;
    float p7;
    float color[4];
};

static_assert(sizeof(ImageEffectPushConstants) == kRhiImageEffectPushConstantBytes,
              "push constant layout must match image_effect.hlsl");
static_assert(offsetof(ImageEffectPushConstants, color) == 64,
              "push constant color offset must match image_effect.hlsl");

int hex_value(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

bool parse_color(std::string_view text, std::uint8_t& r, std::uint8_t& g,
                 std::uint8_t& b) {
    if (!text.empty() && text.front() == '#') {
        text.remove_prefix(1);
    }
    if (text.size() != 6) {
        return false;
    }
    int values[3] = {0, 0, 0};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const int high = hex_value(text[channel * 2]);
        const int low = hex_value(text[channel * 2 + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        values[channel] = (high << 4) | low;
    }
    r = static_cast<std::uint8_t>(values[0]);
    g = static_cast<std::uint8_t>(values[1]);
    b = static_cast<std::uint8_t>(values[2]);
    return true;
}

std::string string_param(const ParamSet& params, const std::string& name,
                         const std::string& fallback) {
    const auto iterator = params.constants.find(name);
    if (iterator == params.constants.end()) {
        return fallback;
    }
    if (const auto* value = std::get_if<std::string>(&iterator->second)) {
        return *value;
    }
    return fallback;
}

std::int64_t integer_param(const ParamSet& params, const std::string& name,
                           std::int64_t fallback) {
    const auto iterator = params.constants.find(name);
    if (iterator == params.constants.end()) {
        return fallback;
    }
    if (const auto* value = std::get_if<std::int64_t>(&iterator->second)) {
        return *value;
    }
    if (const auto* value = std::get_if<float>(&iterator->second)) {
        return static_cast<std::int64_t>(*value);
    }
    return fallback;
}

}  // namespace

RhiImageEffectBackend::RhiImageEffectBackend(EffectType type) : type_(type) {}

base::Status RhiImageEffectBackend::apply(const ImageEffectRequest& request,
                                          FrameData& output) {
    if (request.input == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "effect input is missing");
    }
    const PortDesc& output_desc = request.output_desc;
    if (output_desc.format != PixelFormat::RGBA8Unorm ||
        !output_desc.resolution.valid()) {
        return base::Status::error(
            base::ErrorCode::kNotSupported,
            "RHI image effect requires a valid RGBA8 output description");
    }
    const std::uint32_t width = static_cast<std::uint32_t>(output_desc.resolution.width);
    const std::uint32_t height =
        static_cast<std::uint32_t>(output_desc.resolution.height);
    const std::size_t pixel_count = static_cast<std::size_t>(width) *
                                    static_cast<std::size_t>(height);
    const std::size_t required_bytes = pixel_count * 4U;
    if (request.input->bytes.size() < required_bytes) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "effect input frame is incomplete");
    }
    const FrameNumber timeline_frame = request.timeline_frame;
    ImageEffectPushConstants constants{};
    constants.width = width;
    constants.height = height;
    constants.frame = static_cast<std::uint32_t>(
        static_cast<std::uint64_t>(timeline_frame));
    switch (type_) {
        case EffectType::Brightness: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Brightness);
            constants.p0 =
                request.effect.params.evaluate_number("brightness", timeline_frame, 0.0F) *
                255.0F;
            break;
        }
        case EffectType::Contrast: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Contrast);
            constants.p0 =
                request.effect.params.evaluate_number("contrast", timeline_frame, 1.0F);
            break;
        }
        case EffectType::Saturation: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Saturation);
            constants.p0 =
                request.effect.params.evaluate_number("saturation", timeline_frame, 1.0F);
            break;
        }
        case EffectType::Invert: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Invert);
            constants.p0 = std::clamp(
                request.effect.params.evaluate_number("amount", timeline_frame, 1.0F),
                0.0F, 1.0F);
            break;
        }
        case EffectType::Blur: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Blur);
            break;
        }
        case EffectType::Scale: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Scale);
            constants.p0 = std::clamp(
                request.effect.params.evaluate_number("scale_x", timeline_frame, 1.0F),
                0.01F, 16.0F);
            constants.p1 = std::clamp(
                request.effect.params.evaluate_number("scale_y", timeline_frame, 1.0F),
                0.01F, 16.0F);
            constants.p2 = std::clamp(
                request.effect.params.evaluate_number("center_x", timeline_frame, 0.5F),
                0.0F, 1.0F);
            constants.p3 = std::clamp(
                request.effect.params.evaluate_number("center_y", timeline_frame, 0.5F),
                0.0F, 1.0F);
            break;
        }
        case EffectType::Rotate: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Rotate);
            const float angle = std::clamp(
                request.effect.params.evaluate_number("angle", timeline_frame, 0.0F),
                -360.0F, 360.0F);
            constants.p0 = angle * kDegreesToRadians;
            constants.p1 = std::clamp(
                request.effect.params.evaluate_number("center_x", timeline_frame, 0.5F),
                0.0F, 1.0F);
            constants.p2 = std::clamp(
                request.effect.params.evaluate_number("center_y", timeline_frame, 0.5F),
                0.0F, 1.0F);
            break;
        }
        case EffectType::Grayscale: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Grayscale);
            constants.p0 = std::clamp(
                request.effect.params.evaluate_number("amount", timeline_frame, 1.0F),
                0.0F, 1.0F);
            break;
        }
        case EffectType::Starlight: {
            constants.op = static_cast<std::uint32_t>(EffectOp::Starlight);
            constants.p0 = std::clamp(
                request.effect.params.evaluate_number("density", timeline_frame, 0.12F),
                0.0F, 1.0F);
            constants.p1 = std::clamp(
                request.effect.params.evaluate_number("size", timeline_frame, 0.06F),
                0.01F, 0.5F);
            constants.p2 = std::clamp(
                request.effect.params.evaluate_number("intensity", timeline_frame, 1.2F),
                0.0F, 4.0F);
            constants.p3 = std::clamp(
                request.effect.params.evaluate_number("twinkle_speed", timeline_frame,
                                                      1.5F),
                0.0F, 10.0F);
            const std::int64_t seed = integer_param(request.effect.params, "seed", 0);
            constants.seed =
                static_cast<std::uint32_t>(static_cast<std::uint64_t>(seed));
            std::uint8_t red = 0;
            std::uint8_t green = 0;
            std::uint8_t blue = 0;
            const std::string color_text =
                string_param(request.effect.params, "color", "#fff4c2");
            if (!parse_color(color_text, red, green, blue)) {
                return base::Status::error(base::ErrorCode::kInvalidArgument,
                                           "starlight color is invalid");
            }
            constants.color[0] = static_cast<float>(red) / 255.0F;
            constants.color[1] = static_cast<float>(green) / 255.0F;
            constants.color[2] = static_cast<float>(blue) / 255.0F;
            constants.color[3] = 1.0F;
            break;
        }
        case EffectType::ColorConvert: {
            constants.op = static_cast<std::uint32_t>(EffectOp::ColorConvert);
            break;
        }
        case EffectType::ModelSegmentation:
        case EffectType::ModelGeneric:
        case EffectType::Custom:
        case EffectType::Sticker:
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "effect type {} is not supported by the RHI image backend",
                static_cast<int>(type_));
    }

    output = *request.input;
    output.desc = request.output_desc;
    output.bytes.resize(required_bytes);

    RhiComputeRequest compute;
    compute.shader_name = "image_effect.hlsl";
    compute.push_constant_size = sizeof(constants);
    compute.push_constants = &constants;
    compute.input = request.input->bytes.data();
    compute.input_size = required_bytes;
    compute.output = output.bytes.data();
    compute.output_size = required_bytes;
    compute.group_count_x =
        (static_cast<std::uint32_t>(pixel_count) + kThreadsPerGroup - 1U) /
        kThreadsPerGroup;
    compute.group_count_y = 1;
    compute.group_count_z = 1;
    auto runtime = gpu_runtime();
    if (!runtime.ok()) {
        return runtime.status();
    }
    return runtime.value()->dispatch(compute);
}

}  // namespace rookie::nle
