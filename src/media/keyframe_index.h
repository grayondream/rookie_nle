#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/frame.h"
#include "error/result.h"

namespace rookie::nle {

struct KeyframeEntry {
    FrameNumber frame{0};
    std::int64_t byte_offset{0};

    bool operator==(const KeyframeEntry&) const noexcept = default;
};

class KeyframeIndex {
public:
    static constexpr FrameNumber kMaxSeekDecodeFrames = 120;

    void add(FrameNumber frame, std::int64_t byte_offset);
    void clear() noexcept {
        entries_.clear();
    }

    [[nodiscard]] const KeyframeEntry* floor_keyframe(FrameNumber target) const;
    [[nodiscard]] FrameNumber coarse_seek(FrameNumber target) const;
    [[nodiscard]] FrameNumber decode_distance(FrameNumber keyframe, FrameNumber target) const;
    [[nodiscard]] base::Result<KeyframeEntry> plan_seek(FrameNumber target) const;

    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }
    [[nodiscard]] const std::vector<KeyframeEntry>& entries() const noexcept {
        return entries_;
    }

private:
    std::vector<KeyframeEntry> entries_{};
};

}  // namespace rookie::nle
