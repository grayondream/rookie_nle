#include "algorithm/cpu_image_effect.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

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

bool rgba8_layout(const PortDesc& desc) {
    return desc.format == PixelFormat::RGBA8Unorm && desc.resolution.valid();
}

}  // namespace

CPUImageEffectBackend::CPUImageEffectBackend(EffectType type) : type_(type) {}

base::Status CPUImageEffectBackend::apply(const ImageEffectRequest& request,
                                          FrameData& output) {
    if (request.input == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "effect input is missing");
    }
    output = *request.input;
    output.desc = request.output_desc;
    if (output.bytes.size() < 4) {
        return base::Status::success();
    }
    const FrameNumber timeline_frame = request.timeline_frame;
    switch (type_) {
        case EffectType::Brightness: {
            const float delta =
                request.effect.params.evaluate_number("brightness", timeline_frame, 0.0F) *
                255.0F;
            for (std::size_t index = 0; index + 3 < output.bytes.size(); index += 4) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    output.bytes[index + channel] = clamp_channel(
                        static_cast<float>(output.bytes[index + channel]) + delta);
                }
            }
            break;
        }
        case EffectType::Contrast: {
            const float factor =
                request.effect.params.evaluate_number("contrast", timeline_frame, 1.0F);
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
                request.effect.params.evaluate_number("amount", timeline_frame, 1.0F),
                0.0F, 1.0F);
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
                request.effect.params.evaluate_number("saturation", timeline_frame, 1.0F);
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
            if (!rgba8_layout(request.output_desc)) {
                break;
            }
            const int width = request.output_desc.resolution.width;
            const int height = request.output_desc.resolution.height;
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
        case EffectType::Rotate:
        case EffectType::Grayscale:
        case EffectType::Starlight:
        case EffectType::ModelSegmentation:
        case EffectType::ModelGeneric:
        case EffectType::Custom:
        case EffectType::Sticker:
            return base::Status::error(base::ErrorCode::kNotSupported,
                                       "effect type is not supported by CPU image backend");
    }
    return base::Status::success();
}

}  // namespace rookie::nle
