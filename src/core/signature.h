#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace rookie::nle {

struct ContentSignature {
    std::uint64_t hi{0};
    std::uint64_t lo{0};

    [[nodiscard]] constexpr bool is_nil() const noexcept {
        return hi == 0 && lo == 0;
    }

    constexpr bool operator==(const ContentSignature&) const noexcept = default;
};

class ContentHasher {
public:
    ContentHasher() = default;

    void add_bytes(std::span<const std::uint8_t> bytes);
    void add_u64(std::uint64_t value);
    void add_i64(std::int64_t value);
    void add_float(float value);
    void add_bool(bool value);
    void add_string(std::string_view value);

    [[nodiscard]] ContentSignature finish() const;

private:
    std::uint64_t hi_{14695981039346656037ULL};
    std::uint64_t lo_{1099511628211ULL ^ 0x9e3779b97f4a7c15ULL};
    std::size_t size_{0};
};

[[nodiscard]] ContentSignature hash_bytes(std::span<const std::uint8_t> bytes);
[[nodiscard]] ContentSignature hash_string(std::string_view text);
[[nodiscard]] ContentSignature combine_signatures(const ContentSignature& lhs,
                                                  const ContentSignature& rhs);

}  // namespace rookie::nle
