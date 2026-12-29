#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace rookie::nle {

struct UUID128 {
    std::uint64_t hi{0};
    std::uint64_t lo{0};

    [[nodiscard]] constexpr bool is_nil() const noexcept {
        return hi == 0 && lo == 0;
    }

    [[nodiscard]] std::string to_string() const;
    [[nodiscard]] static std::optional<UUID128> from_string(std::string_view text);

    constexpr bool operator==(const UUID128&) const noexcept = default;
};

struct UUID128Hash {
    [[nodiscard]] std::size_t operator()(const UUID128& uuid) const noexcept {
        const std::uint64_t mixed =
            uuid.hi ^ (uuid.lo + 0x9e3779b97f4a7c15ULL + (uuid.hi << 6) + (uuid.hi >> 2));
        return static_cast<std::size_t>(mixed);
    }
};

using TimelineId = UUID128;
using TrackId = UUID128;
using ClipId = UUID128;
using EffectId = UUID128;
using ModifierId = UUID128;
using NodeId = UUID128;
using TransitionId = UUID128;
using FolderId = UUID128;
using NodeGroupId = UUID128;

[[nodiscard]] UUID128 generate_uuid_v7();
[[nodiscard]] UUID128 derive_uuid(const UUID128& owner, std::string_view role,
                                  std::uint64_t index);

}  // namespace rookie::nle
