#pragma once

#include <cstdint>
#include <string>

namespace rookie::nle {

struct RhiCapabilitySnapshot {
    bool available{false};
    std::string device_name{};
    std::string error{};
    std::uint32_t backend{0};
    std::uint32_t bindless_caps{0};
    std::uint32_t modern_caps{0};
    std::uint32_t external_caps{0};
    std::uint32_t indirect_caps{0};
};

[[nodiscard]] const RhiCapabilitySnapshot& rhi_capability_snapshot();

}  // namespace rookie::nle
