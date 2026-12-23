#pragma once

#include <cstdint>
#include <limits>
#include <optional>
#include <numeric>

namespace rookie::nle {

using FrameNumber = std::int64_t;
using TimelineVersion = std::uint64_t;

struct FrameRange {
    FrameNumber start{0};
    FrameNumber duration{0};

    [[nodiscard]] constexpr FrameNumber end() const noexcept {
        return start + duration;
    }

    [[nodiscard]] constexpr bool empty() const noexcept {
        return duration <= 0;
    }

    [[nodiscard]] constexpr bool valid() const noexcept {
        if (start < 0 || duration < 0) {
            return false;
        }
        return start <= std::numeric_limits<FrameNumber>::max() - duration;
    }

    [[nodiscard]] constexpr bool contains(FrameNumber frame) const noexcept {
        return frame >= start && frame < end();
    }

    [[nodiscard]] constexpr std::optional<FrameRange> intersect(const FrameRange& other) const
        noexcept {
        const FrameNumber begin = start > other.start ? start : other.start;
        const FrameNumber finish = end() < other.end() ? end() : other.end();
        if (finish <= begin) {
            return std::nullopt;
        }
        return FrameRange{begin, finish - begin};
    }

    constexpr bool operator==(const FrameRange&) const noexcept = default;
};

struct Rational {
    std::int64_t num{1};
    std::int64_t den{1};

    Rational() = default;

    Rational(std::int64_t numerator, std::int64_t denominator) {
        if (denominator == 0) {
            num = numerator;
            den = 0;
            return;
        }
        if (denominator < 0) {
            numerator = -numerator;
            denominator = -denominator;
        }
        const std::int64_t divisor = std::gcd(numerator, denominator);
        num = numerator / divisor;
        den = denominator / divisor;
    }

    [[nodiscard]] bool valid() const noexcept {
        return den > 0 && num >= 0;
    }

    [[nodiscard]] std::optional<Rational> inverse() const {
        if (num <= 0 || den <= 0) {
            return std::nullopt;
        }
        return Rational{den, num};
    }

    constexpr bool operator==(const Rational&) const noexcept = default;
};

}  // namespace rookie::nle
