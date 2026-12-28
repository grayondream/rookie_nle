#pragma once

#include "algorithm/sticker_renderer.h"

namespace rookie::nle {

class RhiStickerRendererBackend final : public StickerRendererBackend {
public:
    [[nodiscard]] std::string_view type_name() const noexcept override {
        return "rhi-sticker-renderer";
    }
    [[nodiscard]] base::Status render(const FrameData& input, const StickerParams& params,
                                      FrameData& output) override;
};

}  // namespace rookie::nle
