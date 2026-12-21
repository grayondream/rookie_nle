#pragma once

#include "error/status.h"
#include "timeline/timeline.h"

namespace rookie::nle {

class TimelineStore {
public:
    virtual ~TimelineStore() = default;
    virtual base::Status save_snapshot(const Timeline& timeline) = 0;
    virtual base::Status save_recovery_point(const Timeline& timeline) = 0;
};

}  // namespace rookie::nle
