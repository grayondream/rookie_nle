#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "error/result.h"

namespace rookie::nle {

inline constexpr int kCurrentTimelineSchemaVersion = 5;
inline constexpr int kCurrentDatabaseSchemaVersion = 2;

struct Migration {
    int from_version{0};
    int to_version{0};
    std::function<base::Result<std::vector<std::uint8_t>>(std::vector<std::uint8_t>)> apply{};
};

class MigrationChain {
public:
    void add(Migration migration);
    [[nodiscard]] int current_version() const noexcept;
    [[nodiscard]] base::Result<std::vector<std::uint8_t>> migrate(
        int from_version, std::vector<std::uint8_t> payload) const;

private:
    std::vector<Migration> migrations_{};
};

}  // namespace rookie::nle
