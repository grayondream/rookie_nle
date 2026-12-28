#pragma once

#include "algorithm/compositor.h"

namespace rookie::nle {

class RhiCompositorBackend final : public CompositorBackend {
public:
    [[nodiscard]] std::string_view type_name() const noexcept override {
        return "rhi-compositor";
    }
    [[nodiscard]] base::Status composite(const CompositorRequest& request,
                                         FrameData& output) override;
};

}  // namespace rookie::nle
