#include "algorithm/cpu_sticker_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rookie::nle {
namespace {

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

bool parse_color(std::string_view text, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) {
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

std::uint8_t blend_channel(std::uint8_t base, std::uint8_t overlay, float alpha) {
    const float value = static_cast<float>(base) * (1.0F - alpha) +
                        static_cast<float>(overlay) * alpha;
    return static_cast<std::uint8_t>(std::clamp(std::lround(value), 0L, 255L));
}

}  // namespace

base::Status CPUStickerRendererBackend::render(const FrameData& input,
                                               const StickerParams& params,
                                               FrameData& output) {
    if (input.desc.format != PixelFormat::RGBA8Unorm || !input.desc.resolution.valid()) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   "CPU sticker renderer requires RGBA8 input");
    }
    const int width = input.desc.resolution.width;
    const int height = input.desc.resolution.height;
    const std::size_t required = static_cast<std::size_t>(width) *
                                 static_cast<std::size_t>(height) * 4;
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
    output = input;
    const float scale = std::clamp(params.scale, 0.01F, 1.0F);
    const int box_width = std::max(
        1, static_cast<int>(std::lround(static_cast<float>(std::min(width, height)) * scale)));
    const int box_height = box_width;
    const float normalized_x = std::clamp(params.x, 0.0F, 1.0F);
    const float normalized_y = std::clamp(params.y, 0.0F, 1.0F);
    const int center_x =
        std::clamp(static_cast<int>(std::lround(normalized_x * static_cast<float>(width - 1))),
                   0, width - 1);
    const int center_y =
        std::clamp(static_cast<int>(std::lround(normalized_y * static_cast<float>(height - 1))),
                   0, height - 1);
    const int x0 = std::max(0, center_x - box_width / 2);
    const int y0 = std::max(0, center_y - box_height / 2);
    const int x1 = std::min(width - 1, center_x + box_width / 2);
    const int y1 = std::min(height - 1, center_y + box_height / 2);
    const float alpha = std::clamp(params.opacity, 0.0F, 1.0F);
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const std::size_t index =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(x)) *
                4;
            output.bytes[index] = blend_channel(output.bytes[index], red, alpha);
            output.bytes[index + 1] = blend_channel(output.bytes[index + 1], green, alpha);
            output.bytes[index + 2] = blend_channel(output.bytes[index + 2], blue, alpha);
            output.bytes[index + 3] = std::max(
                output.bytes[index + 3], static_cast<std::uint8_t>(std::lround(alpha * 255.0F)));
        }
    }
    output.desc = input.desc;
    return base::Status::success();
}

}  // namespace rookie::nle
