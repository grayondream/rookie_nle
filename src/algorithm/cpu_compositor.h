#pragma once

#include "algorithm/compositor.h"

namespace rookie::nle {

class CPUCompositorBackend final : public CompositorBackend {
public:
    [[nodiscard]] std::string_view type_name() const noexcept override {
        return "cpu-compositor";
    }
    [[nodiscard]] base::Status composite(const CompositorRequest& request,
                                         FrameData& output) override;
};

class CPUTransitionRendererBackend final : public TransitionRendererBackend {
public:
    [[nodiscard]] std::string_view type_name() const noexcept override {
        return "cpu-transition-renderer";
    }
    [[nodiscard]] base::Status render(const TransitionRequest& request,
                                      FrameData& output) override;
};

}  // namespace rookie::nle
