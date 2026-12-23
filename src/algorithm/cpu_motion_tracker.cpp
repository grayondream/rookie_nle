#include "algorithm/cpu_motion_tracker.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rookie::nle {
namespace {

struct Centroid {
    float x{0.0F};
    float y{0.0F};
    float weight{0.0F};
};

Centroid frame_centroid(const FrameData& frame) {
    const int width = frame.desc.resolution.width;
    const int height = frame.desc.resolution.height;
    if (width <= 0 || height <= 0 || frame.bytes.size() < 4) {
        return {};
    }
    const std::size_t pixels = static_cast<std::size_t>(width) *
                               static_cast<std::size_t>(height);
    if (frame.bytes.size() < pixels * 4) {
        return {};
    }
    double sum_x = 0.0;
    double sum_y = 0.0;
    double sum_weight = 0.0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t index =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(x)) *
                4;
            const double luma = 0.299 * frame.bytes[index] + 0.587 * frame.bytes[index + 1] +
                                0.114 * frame.bytes[index + 2];
            const double weight = luma + 1.0;
            sum_x += weight * x;
            sum_y += weight * y;
            sum_weight += weight;
        }
    }
    if (sum_weight <= 0.0) {
        return {};
    }
    return Centroid{static_cast<float>(sum_x / sum_weight),
                    static_cast<float>(sum_y / sum_weight),
                    static_cast<float>(sum_weight)};
}

}  // namespace

base::Status CPUMotionTrackerBackend::track(const std::vector<FrameData>& frames,
                                            TrackData& output) {
    output.samples.clear();
    output.samples.reserve(frames.size());
    Centroid previous;
    bool has_previous = false;
    for (const FrameData& frame : frames) {
        TrackSample sample;
        sample.frame = frame.source_frame;
        const Centroid current = frame_centroid(frame);
        if (has_previous) {
            sample.dx = current.x - previous.x;
            sample.dy = current.y - previous.y;
            const float scale = std::max(1.0F, static_cast<float>(
                                                   std::max(frame.desc.resolution.width,
                                                            frame.desc.resolution.height)));
            sample.confidence = std::clamp(
                1.0F - (std::abs(sample.dx) + std::abs(sample.dy)) / scale, 0.0F, 1.0F);
        } else {
            sample.confidence = current.weight > 0.0F ? 1.0F : 0.0F;
        }
        output.samples.push_back(sample);
        previous = current;
        has_previous = true;
    }
    return base::Status::success();
}

}  // namespace rookie::nle
