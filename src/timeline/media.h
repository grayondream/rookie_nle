#pragma once

#include <cstdint>
#include <string>
#include <variant>

#include "core/frame.h"
#include "core/media_value.h"
#include "core/uuid.h"

namespace rookie::nle {

struct MediaRef {
    UUID128 media_id{};
    std::string path{};
    std::uint64_t file_size{0};
    std::int64_t mtime_ns{0};
    std::uint64_t hash_prefix{0};
    std::int32_t stream_index{0};
    Resolution resolution{1920, 1080};
    PixelFormat pixel_format{PixelFormat::RGBA8Unorm};
    std::int32_t sample_rate{48000};
    bool offline{false};

    constexpr bool operator==(const MediaRef&) const noexcept = default;
};

struct NestedTimeline {
    TimelineId inner{};

    constexpr bool operator==(const NestedTimeline&) const noexcept = default;
};

using ClipSource = std::variant<MediaRef, NestedTimeline>;

}  // namespace rookie::nle
