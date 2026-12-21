#include "core/uuid.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <mutex>

#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
#include <uuid/uuid.h>
#endif

namespace rookie::nle {
namespace {

std::mutex& uuid_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t value = (state += 0x9e3779b97f4a7c15ULL);
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

void stamp_version_bits(UUID128& uuid) {
    uuid.hi = (uuid.hi & ~(0xFULL << 12)) | (0x7ULL << 12);
    uuid.hi = (uuid.hi & ~(0x3ULL << 62)) | (0x2ULL << 62);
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

int hex_value(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

}  // namespace

std::string UUID128::to_string() const {
    std::array<char, 37> buffer{};
    std::snprintf(buffer.data(), buffer.size(), "%08x-%04x-%04x-%04x-%012llx",
                  static_cast<unsigned int>(hi >> 32),
                  static_cast<unsigned int>((hi >> 16) & 0xFFFFU),
                  static_cast<unsigned int>(hi & 0xFFFFU),
                  static_cast<unsigned int>(lo >> 48),
                  static_cast<unsigned long long>(lo & 0x0000FFFFFFFFFFFFULL));
    return std::string(buffer.data());
}

std::optional<UUID128> UUID128::from_string(std::string_view text) {
    std::array<int, 32> digits{};
    std::size_t count = 0;
    for (const char character : text) {
        if (character == '-') {
            continue;
        }
        const int value = hex_value(character);
        if (value < 0 || count >= digits.size()) {
            return std::nullopt;
        }
        digits[count++] = value;
    }
    if (count != digits.size()) {
        return std::nullopt;
    }
    UUID128 uuid;
    for (std::size_t index = 0; index < 16; ++index) {
        const std::uint8_t byte = static_cast<std::uint8_t>((digits[index * 2] << 4) |
                                                             digits[index * 2 + 1]);
        if (index < 8) {
            uuid.hi = (uuid.hi << 8) | byte;
        } else {
            uuid.lo = (uuid.lo << 8) | byte;
        }
    }
    return uuid;
}

UUID128 generate_uuid_v7() {
    std::array<std::uint8_t, 16> bytes{};
    {
        const std::lock_guard<std::mutex> lock(uuid_mutex());
#if defined(__linux__)
        uuid_t generated{};
        uuid_generate_time_v7(generated);
        std::memcpy(bytes.data(), generated, bytes.size());
#elif defined(__unix__) || defined(__APPLE__)
        uuid_t generated{};
        uuid_generate(generated);
        std::memcpy(bytes.data(), generated, bytes.size());
#else
        static std::uint64_t fallback_state = 0x0123456789abcdefULL;
        for (std::size_t index = 0; index < 2; ++index) {
            const std::uint64_t value = splitmix64(fallback_state);
            for (std::size_t byte = 0; byte < 8; ++byte) {
                bytes[index * 8 + byte] = static_cast<std::uint8_t>(value >> (byte * 8));
            }
        }
#endif
    }
    UUID128 uuid;
    for (std::size_t index = 0; index < 8; ++index) {
        uuid.hi = (uuid.hi << 8) | bytes[index];
        uuid.lo = (uuid.lo << 8) | bytes[index + 8];
    }
    stamp_version_bits(uuid);
    return uuid;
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
