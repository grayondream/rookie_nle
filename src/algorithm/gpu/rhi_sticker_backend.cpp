#include "algorithm/gpu/rhi_sticker_backend.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "algorithm/gpu/rhi_gpu_runtime.h"

namespace rookie::nle {
namespace {

constexpr std::uint32_t kThreadsPerGroup = 64;

struct StickerPushConstants {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t x0;
    std::uint32_t y0;
    std::uint32_t x1;
    std::uint32_t y1;
    std::uint32_t red;
    std::uint32_t green;
    std::uint32_t blue;
    std::uint32_t alpha_byte;
    float alpha;
    float pad0;
};

static_assert(sizeof(StickerPushConstants) == kRhiStickerPushConstantBytes,
              "push constant layout must match sticker.hlsl");
static_assert(offsetof(StickerPushConstants, alpha) == 40,
              "push constant alpha offset must match sticker.hlsl");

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

}  // namespace

base::Status RhiStickerRendererBackend::render(const FrameData& input,
                                               const StickerParams& params,
                                               FrameData& output) {
    if (input.desc.format != PixelFormat::RGBA8Unorm ||
        !input.desc.resolution.valid()) {
        return base::Status::error(
            base::ErrorCode::kNotSupported,
            "RHI sticker renderer requires RGBA8 input");
    }
    const int width = input.desc.resolution.width;
    const int height = input.desc.resolution.height;
    const std::size_t required = static_cast<std::size_t>(width) *
                                 static_cast<std::size_t>(height) * 4U;
    if (input.bytes.size() < required) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "sticker input frame is incomplete");
    }
    std::uint8_t red = 255;
    std::uint8_t green = 255;
    std::uint8_t blue = 255;
    if (!parse_color(params.color, red, green, blue)) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "sticker color is invalid");
    }
    const float scale = std::clamp(params.scale, 0.01F, 1.0F);
    const int box_width = std::max(
        1, static_cast<int>(
               std::lround(static_cast<float>(std::min(width, height)) * scale)));
    const int box_height = box_width;
    const float normalized_x = std::clamp(params.x, 0.0F, 1.0F);
    const float normalized_y = std::clamp(params.y, 0.0F, 1.0F);
    const int center_x =
        std::clamp(static_cast<int>(
                       std::lround(normalized_x * static_cast<float>(width - 1))),
                   0, width - 1);
    const int center_y =
        std::clamp(static_cast<int>(
                       std::lround(normalized_y * static_cast<float>(height - 1))),
                   0, height - 1);
    const int x0 = std::max(0, center_x - box_width / 2);
    const int y0 = std::max(0, center_y - box_height / 2);
    const int x1 = std::min(width - 1, center_x + box_width / 2);
    const int y1 = std::min(height - 1, center_y + box_height / 2);
    const float alpha = std::clamp(params.opacity, 0.0F, 1.0F);

    StickerPushConstants constants{};
    constants.width = static_cast<std::uint32_t>(width);
    constants.height = static_cast<std::uint32_t>(height);
    constants.x0 = static_cast<std::uint32_t>(x0);
    constants.y0 = static_cast<std::uint32_t>(y0);
    constants.x1 = static_cast<std::uint32_t>(x1);
    constants.y1 = static_cast<std::uint32_t>(y1);
    constants.red = red;
    constants.green = green;
    constants.blue = blue;
    constants.alpha_byte =
        static_cast<std::uint32_t>(std::lround(alpha * 255.0F));
    constants.alpha = alpha;

    output = input;
    const std::size_t pixel_count = required / 4U;
    RhiComputeRequest compute;
    compute.shader_name = "sticker.hlsl";
    compute.push_constant_size = sizeof(constants);
    compute.push_constants = &constants;
    compute.input = input.bytes.data();
    compute.input_size = required;
    compute.output = output.bytes.data();
    compute.output_size = required;
    compute.group_count_x =
        (static_cast<std::uint32_t>(pixel_count) + kThreadsPerGroup - 1U) /
        kThreadsPerGroup;
    compute.group_count_y = 1;
    compute.group_count_z = 1;
    auto runtime = gpu_runtime();
    if (!runtime.ok()) {
        return runtime.status();
    }
    const base::Status dispatched = runtime.value()->dispatch(compute);
    if (!dispatched.ok()) {
        return dispatched;
    }
    output.desc = input.desc;
    return base::Status::success();
}

}  // namespace rookie::nle
