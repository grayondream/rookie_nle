#pragma once

#include "algorithm/compositor.h"

namespace rookie::nle {

class RhiTransitionRendererBackend final : public TransitionRendererBackend {
public:
    [[nodiscard]] std::string_view type_name() const noexcept override {
        return "rhi-transition-renderer";
    }
    [[nodiscard]] base::Status render(const TransitionRequest& request,
                                      FrameData& output) override;
};

}  // namespace rookie::nle
