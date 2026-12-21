#pragma once

#include <cstddef>
#include <cstdint>

#include "graph/node.h"
#include "timeline/effect.h"

namespace rookie::nle {

[[nodiscard]] std::size_t frame_byte_size(const PortDesc& desc) noexcept;
[[nodiscard]] std::uint8_t clamp_channel(float value);
[[nodiscard]] ParamBlock signature_param_block(const ContentSignature& signature);
[[nodiscard]] FrameData make_black_frame(const PortDesc& desc);
[[nodiscard]] FrameNumber clamp_frame(FrameNumber frame, const FrameRange& range);
void hash_port_desc(ContentHasher& hasher, const PortDesc& desc);
[[nodiscard]] FrameData blend_frames(const FrameData& bottom, const FrameData& top,
                                     float opacity);
[[nodiscard]] FrameData blend_transition(const FrameData& previous, const FrameData& next,
                                         TransKind kind, float progress);
[[nodiscard]] bool same_rgba_layout(const PortDesc& desc);
[[nodiscard]] FrameData scale_nearest(const FrameData& input, const Resolution& target);

}  // namespace rookie::nle
