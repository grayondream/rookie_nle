#include "algorithm/motion_tracker.h"

#include <map>
#include <mutex>
#include <utility>

#include "algorithm/cpu_motion_tracker.h"

namespace rookie::nle {
namespace {

using Factories = std::map<AlgorithmBackendKind, MotionTrackerBackendFactory>;

std::mutex& registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

Factories& factories() {
    static Factories registry;
    return registry;
}

std::once_flag& builtin_once() {
    static std::once_flag once;
    return once;
}

AlgorithmBackendKind resolve_kind(AlgorithmBackendKind kind) {
    return kind == AlgorithmBackendKind::Auto ? AlgorithmBackendKind::CPU : kind;
}

void ensure_builtin_backends() {
    std::call_once(builtin_once(), []() {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        factories().try_emplace(AlgorithmBackendKind::CPU,
                                []() -> std::unique_ptr<MotionTrackerBackend> {
                                    return std::make_unique<CPUMotionTrackerBackend>();
                                });
    });
}

}  // namespace

MotionTracker::MotionTracker() = default;
MotionTracker::~MotionTracker() = default;
MotionTracker::MotionTracker(MotionTracker&&) noexcept = default;
MotionTracker& MotionTracker::operator=(MotionTracker&&) noexcept = default;

MotionTracker::MotionTracker(std::unique_ptr<MotionTrackerBackend> backend,
                             AlgorithmBackendKind kind)
    : backend_(std::move(backend)), backend_kind_(kind) {}

base::Result<MotionTracker> MotionTracker::create(AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    MotionTrackerBackendFactory factory;
    {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        const auto iterator = factories().find(resolved);
        if (iterator == factories().end()) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "motion tracker backend kind {} is not available",
                static_cast<int>(resolved));
        }
        factory = iterator->second;
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "motion tracker backend factory is empty");
    }
    auto backend = factory();
    if (backend == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "motion tracker backend factory returned null");
    }
    return MotionTracker(std::move(backend), resolved);
}

base::Status MotionTracker::track(const std::vector<FrameData>& frames, TrackData& output) {
    if (backend_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "motion tracker is not initialized");
    }
    return backend_->track(frames, output);
}

base::Status register_motion_tracker_backend(AlgorithmBackendKind kind,
                                             MotionTrackerBackendFactory factory) {
    if (kind == AlgorithmBackendKind::Auto) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "motion tracker backend kind 'auto' is not concrete");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "motion tracker backend factory is empty");
    }
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    factories()[kind] = std::move(factory);
    return base::Status::success();
}

void unregister_motion_tracker_backend(AlgorithmBackendKind kind) noexcept {
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    factories().erase(kind);
}

bool has_motion_tracker_backend(AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    const std::lock_guard<std::mutex> lock(registry_mutex());
    return factories().contains(resolved);
}

}  // namespace rookie::nle
