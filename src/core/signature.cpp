#include "core/signature.h"

#include <array>

namespace rookie::nle {
namespace {

std::uint64_t mix64(std::uint64_t value) {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

std::array<std::uint8_t, 8> little_endian(std::uint64_t value) {
    std::array<std::uint8_t, 8> bytes{};
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<std::uint8_t>(value >> (index * 8));
    }
    return bytes;
}

}  // namespace

void ContentHasher::add_bytes(std::span<const std::uint8_t> bytes) {
    for (const std::uint8_t byte : bytes) {
        hi_ ^= byte;
        hi_ *= 0x100000001b3ULL;
        lo_ ^= static_cast<std::uint8_t>(byte ^ 0xA5U);
        lo_ *= 0x100000001b3ULL;
        lo_ = (lo_ << 13) | (lo_ >> 51);
    }
    size_ += bytes.size();
}

void ContentHasher::add_u64(std::uint64_t value) {
    const auto bytes = little_endian(value);
    add_bytes(bytes);
}

void ContentHasher::add_i64(std::int64_t value) {
    add_u64(static_cast<std::uint64_t>(value));
}

void ContentHasher::add_float(float value) {
    add_u64(std::bit_cast<std::uint32_t>(value));
}

void ContentHasher::add_bool(bool value) {
    add_u64(value ? 1U : 0U);
}

void ContentHasher::add_string(std::string_view value) {
    add_u64(value.size());
    for (const char character : value) {
        const std::uint8_t byte =
            static_cast<std::uint8_t>(static_cast<unsigned char>(character));
        add_bytes(std::span<const std::uint8_t>(&byte, 1));
    }
}

ContentSignature ContentHasher::finish() const {
    std::uint64_t hi = mix64(hi_ ^ static_cast<std::uint64_t>(size_));
    std::uint64_t lo = mix64(lo_ + 0x9e3779b97f4a7c15ULL + static_cast<std::uint64_t>(size_));
    hi ^= lo >> 17;
    lo ^= hi << 23;
    if (hi == 0 && lo == 0) {
        lo = 1;
    }
    return ContentSignature{hi, lo};
}

ContentSignature hash_bytes(std::span<const std::uint8_t> bytes) {
    ContentHasher hasher;
    hasher.add_bytes(bytes);
    return hasher.finish();
}

ContentSignature hash_string(std::string_view text) {
    ContentHasher hasher;
    hasher.add_string(text);
    return hasher.finish();
}

ContentSignature combine_signatures(const ContentSignature& lhs, const ContentSignature& rhs) {
    ContentHasher hasher;
    hasher.add_u64(lhs.hi);
    hasher.add_u64(lhs.lo);
    hasher.add_u64(rhs.hi);
    hasher.add_u64(rhs.lo);
    return hasher.finish();
}

}  // namespace rookie::nle
