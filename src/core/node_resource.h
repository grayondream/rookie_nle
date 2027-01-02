#pragma once

#include <cstdint>

namespace rookie::nle {

enum class NodeResource : std::uint64_t {
    None = 0,
    Cpu = 1ULL << 0,
    Gpu = 1ULL << 1,
    Decoder = 1ULL << 2,
    Encoder = 1ULL << 3,
    Infer = 1ULL << 4,
    Io = 1ULL << 5,
};

}  // namespace rookie::nle
