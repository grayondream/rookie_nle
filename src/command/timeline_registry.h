#pragma once

#include <memory>
#include <mutex>
#include <unordered_map>

#include "error/result.h"
#include "timeline/timeline.h"

namespace rookie::nle {

class TimelineRegistry {
public:
    void publish(std::shared_ptr<const Timeline> timeline);
    [[nodiscard]] base::Result<std::shared_ptr<const Timeline>> resolve(
        TimelineVersion version) const;
    [[nodiscard]] bool contains(TimelineVersion version) const;
    [[nodiscard]] TimelineVersion latest_version() const;
    void clear();

private:
    mutable std::mutex mutex_{};
    std::unordered_map<TimelineVersion, std::shared_ptr<const Timeline>> snapshots_{};
    TimelineVersion latest_version_{0};
    bool has_latest_{false};
};

}  // namespace rookie::nle
