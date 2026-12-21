#include "graph/effect_node.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "graph/node_utils.h"

namespace rookie::nle {
namespace {

bool is_model_effect(EffectType type) {
    return type == EffectType::ModelSegmentation || type == EffectType::ModelGeneric;
}

}  // namespace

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

}  // namespace rookie::nle
