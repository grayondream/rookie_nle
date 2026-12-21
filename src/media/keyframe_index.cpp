#include "media/keyframe_index.h"

#include <algorithm>

namespace rookie::nle {

void KeyframeIndex::add(FrameNumber frame, std::int64_t byte_offset) {
    const auto iterator = std::lower_bound(
        entries_.begin(), entries_.end(), frame,
        [](const KeyframeEntry& entry, FrameNumber value) { return entry.frame < value; });
    if (iterator != entries_.end() && iterator->frame == frame) {
        iterator->byte_offset = byte_offset;
        return;
    }
    entries_.insert(iterator, KeyframeEntry{frame, byte_offset});
}

const KeyframeEntry* KeyframeIndex::floor_keyframe(FrameNumber target) const {
    if (entries_.empty() || target < entries_.front().frame) {
        return nullptr;
    }
    const auto iterator = std::upper_bound(
        entries_.begin(), entries_.end(), target,
        [](FrameNumber value, const KeyframeEntry& entry) { return value < entry.frame; });
    if (iterator == entries_.begin()) {
        return nullptr;
    }
    return &*(iterator - 1);
}

FrameNumber KeyframeIndex::coarse_seek(FrameNumber target) const {
    const KeyframeEntry* floor = floor_keyframe(target);
    return floor == nullptr ? target : floor->frame;
}

FrameNumber KeyframeIndex::decode_distance(FrameNumber keyframe, FrameNumber target) const {
    return target >= keyframe ? target - keyframe : keyframe - target;
}

base::Result<KeyframeEntry> KeyframeIndex::plan_seek(FrameNumber target) const {
    if (target < 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "seek target frame is negative");
    }
    const KeyframeEntry* floor = floor_keyframe(target);
    if (floor == nullptr) {
        if (entries_.empty()) {
            if (target > kMaxSeekDecodeFrames) {
                return base::Status::errorf(
                    base::ErrorCode::kOutOfRange,
                    "SeekTooExpensive: no keyframe index for target frame {}", target);
            }
            return KeyframeEntry{0, 0};
        }
        return base::Status::errorf(base::ErrorCode::kNotFound,
                                    "no keyframe before target frame {}", target);
    }
    const FrameNumber distance = decode_distance(floor->frame, target);
    if (distance > kMaxSeekDecodeFrames) {
        return base::Status::errorf(
            base::ErrorCode::kOutOfRange,
            "SeekTooExpensive: target frame {} is {} frames after keyframe {}", target,
            distance, floor->frame);
    }
    return *floor;
}

}  // namespace rookie::nle
