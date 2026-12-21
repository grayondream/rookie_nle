#pragma once

#include <cstdint>
#include <string>

#include "timeline/media.h"

namespace rookie::nle {

struct ResourceLease {
    MediaRef media{};
    PixelFormat target_format{PixelFormat::RGBA8Unorm};
    Resolution target_resolution{};
    ProxyMode proxy_mode{ProxyMode::Original};
    std::uint64_t estimated_bytes{0};

    bool operator==(const ResourceLease&) const noexcept = default;
};

}  // namespace rookie::nle
