#pragma once

#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "algorithm/backend_kind.h"
#include "core/frame_data.h"
#include "error/result.h"

namespace rookie::nle {

struct TrackSample {
    FrameNumber frame{0};
    float dx{0.0F};
    float dy{0.0F};
    float confidence{0.0F};
};

struct TrackData {
    std::vector<TrackSample> samples{};
};

class MotionTrackerBackend {
public:
    virtual ~MotionTrackerBackend() = default;
    [[nodiscard]] virtual std::string_view type_name() const noexcept = 0;
    [[nodiscard]] virtual base::Status track(const std::vector<FrameData>& frames,
                                             TrackData& output) = 0;
};

using MotionTrackerBackendFactory =
    std::function<std::unique_ptr<MotionTrackerBackend>()>;

class MotionTracker {
public:
    MotionTracker();
    ~MotionTracker();
    MotionTracker(MotionTracker&&) noexcept;
    MotionTracker& operator=(MotionTracker&&) noexcept;
    MotionTracker(const MotionTracker&) = delete;
    MotionTracker& operator=(const MotionTracker&) = delete;

    static base::Result<MotionTracker> create(
        AlgorithmBackendKind kind = AlgorithmBackendKind::Auto);
    [[nodiscard]] base::Status track(const std::vector<FrameData>& frames,
                                     TrackData& output);
    [[nodiscard]] AlgorithmBackendKind backend_kind() const noexcept {
        return backend_kind_;
    }

private:
    explicit MotionTracker(std::unique_ptr<MotionTrackerBackend> backend,
                           AlgorithmBackendKind kind);
    std::unique_ptr<MotionTrackerBackend> backend_{};
    AlgorithmBackendKind backend_kind_{AlgorithmBackendKind::Auto};
};

[[nodiscard]] base::Status register_motion_tracker_backend(
    AlgorithmBackendKind kind, MotionTrackerBackendFactory factory);
void unregister_motion_tracker_backend(AlgorithmBackendKind kind) noexcept;
[[nodiscard]] bool has_motion_tracker_backend(
    AlgorithmBackendKind kind = AlgorithmBackendKind::Auto);

}  // namespace rookie::nle
