#include "core/uuid.h"

#include <cstdint>

#include "uuid/uuid.h"

namespace rookie::nle {
namespace {

base::Uuid to_base_uuid(const UUID128& uuid) {
    base::Uuid::Bytes bytes{};
    for (std::size_t index = 0; index < 8; ++index) {
        bytes[index] = static_cast<std::uint8_t>(uuid.hi >> ((7 - index) * 8));
        bytes[index + 8] = static_cast<std::uint8_t>(uuid.lo >> ((7 - index) * 8));
    }
    return base::Uuid{bytes};
}

UUID128 from_base_uuid(const base::Uuid& uuid) {
    const base::Uuid::Bytes& bytes = uuid.bytes();
    UUID128 result;
    for (std::size_t index = 0; index < 8; ++index) {
        result.hi = (result.hi << 8) | bytes[index];
        result.lo = (result.lo << 8) | bytes[index + 8];
    }
    return result;
}

std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t value = (state += 0x9e3779b97f4a7c15ULL);
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

void stamp_version_bits(UUID128& uuid) {
    uuid.hi = (uuid.hi & ~(0xFULL << 12)) | (0x7ULL << 12);
    uuid.lo = (uuid.lo & ~(0x3ULL << 62)) | (0x2ULL << 62);
}

std::uint64_t hash_text(std::uint64_t seed, std::string_view text) {
    std::uint64_t hash = seed;
    for (const char character : text) {
        const std::uint8_t byte =
            static_cast<std::uint8_t>(static_cast<unsigned char>(character));
        hash ^= byte;
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

}  // namespace

std::string UUID128::to_string() const {
    return to_base_uuid(*this).to_string();
}

std::optional<UUID128> UUID128::from_string(std::string_view text) {
    const auto parsed = base::Uuid::from_string(text);
    if (!parsed.has_value()) {
        return std::nullopt;
    }
    return from_base_uuid(*parsed);
}

UUID128 generate_uuid_v7() {
    return from_base_uuid(base::generate_uuid_v7());
}

UUID128 derive_uuid(const UUID128& owner, std::string_view role, std::uint64_t index) {
    std::uint64_t hi_state = owner.hi ^ 0x243f6a8885a308d3ULL;
    std::uint64_t lo_state = owner.lo ^ 0x13198a2e03707344ULL;
    hi_state = hash_text(hi_state, role);
    lo_state = hash_text(lo_state, role) ^ 0xa4093822299f31d0ULL;
    hi_state ^= index * 0x9e3779b97f4a7c15ULL;
    lo_state ^= splitmix64(index);
    UUID128 uuid{splitmix64(hi_state), splitmix64(lo_state)};
    stamp_version_bits(uuid);
    if (uuid.is_nil()) {
        uuid.lo = 1;
    }
    return uuid;
}

}  // namespace rookie::nle
