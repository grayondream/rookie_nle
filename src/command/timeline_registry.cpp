#include "command/timeline_registry.h"

namespace rookie::nle {

void TimelineRegistry::publish(std::shared_ptr<const Timeline> timeline) {
    if (!timeline) {
        return;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    const TimelineVersion version = timeline->version;
    snapshots_[version] = std::move(timeline);
    if (!has_latest_ || version >= latest_version_) {
        latest_version_ = version;
        has_latest_ = true;
    }
}

base::Result<std::shared_ptr<const Timeline>> TimelineRegistry::resolve(
    TimelineVersion version) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = snapshots_.find(version);
    if (iterator == snapshots_.end()) {
        return base::Status::errorf(base::ErrorCode::kNotFound,
                                    "timeline version {} is not available", version);
    }
    return iterator->second;
}

bool TimelineRegistry::contains(TimelineVersion version) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return snapshots_.contains(version);
}

TimelineVersion TimelineRegistry::latest_version() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return latest_version_;
}

void TimelineRegistry::clear() {
    const std::lock_guard<std::mutex> lock(mutex_);
    snapshots_.clear();
    latest_version_ = 0;
    has_latest_ = false;
}

}  // namespace rookie::nle
