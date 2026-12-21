#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "error/result.h"
#include "persist/migration.h"
#include "timeline/timeline.h"

namespace rookie::nle {

[[nodiscard]] base::Result<std::vector<std::uint8_t>> serialize_timeline(
    const Timeline& timeline);

[[nodiscard]] base::Result<Timeline> deserialize_timeline(
    std::span<const std::uint8_t> bytes, const MigrationChain* migrations = nullptr);

}  // namespace rookie::nle
