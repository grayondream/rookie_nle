#pragma once

#include "algorithm/image_effect.h"

namespace rookie::nle {

class CPUImageEffectBackend final : public ImageEffectBackend {
public:
    explicit CPUImageEffectBackend(EffectType type);

    [[nodiscard]] std::string_view type_name() const noexcept override {
        return "cpu-image-effect";
    }
    [[nodiscard]] base::Status apply(const ImageEffectRequest& request,
                                     FrameData& output) override;

private:
    EffectType type_{EffectType::Custom};
};

}  // namespace rookie::nle
