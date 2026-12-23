#pragma once

#include "algorithm/motion_tracker.h"

namespace rookie::nle {

class CPUMotionTrackerBackend final : public MotionTrackerBackend {
public:
    [[nodiscard]] std::string_view type_name() const noexcept override {
        return "cpu-motion-tracker";
    }
    [[nodiscard]] base::Status track(const std::vector<FrameData>& frames,
                                     TrackData& output) override;
};

}  // namespace rookie::nle
