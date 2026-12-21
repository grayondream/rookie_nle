#pragma once

#include <cstdint>
#include <string>
#include <variant>

#include "core/frame.h"
#include "core/uuid.h"

namespace rookie::nle {

enum class MediaType {
    Video,
    Audio,
    Metadata,
};

enum class PixelFormat {
    Unknown,
    RGBA8Unorm,
    RGBA16Float,
    NV12,
    YUV420P,
    Float32,
};

struct Resolution {
    std::int32_t width{0};
    std::int32_t height{0};

    [[nodiscard]] constexpr bool valid() const noexcept {
        return width > 0 && height > 0;
    }

    constexpr bool operator==(const Resolution&) const noexcept = default;
};

struct Timebase {
    Rational rate{30, 1};

    constexpr bool operator==(const Timebase&) const noexcept = default;
};

struct PortDesc {
    MediaType media{MediaType::Video};
    PixelFormat format{PixelFormat::RGBA8Unorm};
    Resolution resolution{};
    Timebase timebase{};

    [[nodiscard]] constexpr bool compatible_with(const PortDesc& other) const noexcept {
        return media == other.media && format == other.format &&
               resolution == other.resolution && timebase == other.timebase;
    }

    constexpr bool operator==(const PortDesc&) const noexcept = default;
};

enum class TrackKind {
    Video,
    Audio,
    Subtitle,
};

enum class ProxyMode {
    Original,
    Proxy,
    Baked,
};

struct OutputSpec {
    Resolution resolution{1920, 1080};
    PixelFormat pixel_format{PixelFormat::RGBA8Unorm};
    Rational frame_rate{30, 1};
    MediaType media{MediaType::Video};

    [[nodiscard]] constexpr bool valid() const noexcept {
        return resolution.valid() && frame_rate.valid() && frame_rate.num > 0 &&
               pixel_format != PixelFormat::Unknown;
    }

    constexpr bool operator==(const OutputSpec&) const noexcept = default;
};

struct MediaRef {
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

[[nodiscard]] inline MediaType media_type_for_track(TrackKind kind) noexcept {
    switch (kind) {
        case TrackKind::Video:
            return MediaType::Video;
        case TrackKind::Audio:
            return MediaType::Audio;
        case TrackKind::Subtitle:
            return MediaType::Metadata;
    }
    return MediaType::Video;
}

}  // namespace rookie::nle
