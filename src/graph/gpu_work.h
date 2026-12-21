#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/uuid.h"

namespace rookie::nle {

enum class GpuWorkKind {
    Compute,
    Render,
    Copy,
    DecodeUpload,
    EncodeReadback,
};

struct ResourceSlot {
    NodeId node{};
    int port{0};

    [[nodiscard]] bool is_nil() const noexcept {
        return node.is_nil();
    }

    constexpr bool operator==(const ResourceSlot&) const noexcept = default;
};

struct ResourceSlotHash {
    [[nodiscard]] std::size_t operator()(const ResourceSlot& slot) const noexcept {
        const UUID128Hash hash;
        return hash(slot.node) ^ (static_cast<std::size_t>(slot.port) * 0x9e3779b97f4a7c15ULL);
    }
};

struct ParamBlock {
    std::vector<std::uint8_t> bytes{};

    bool operator==(const ParamBlock&) const noexcept = default;
};

struct GpuWorkDesc {
    using Kind = GpuWorkKind;

    GpuWorkKind kind{GpuWorkKind::Compute};
    std::vector<ResourceSlot> inputs{};
    std::vector<ResourceSlot> outputs{};
    ParamBlock params{};
    std::uint64_t required_caps{0};
};

inline constexpr std::uint64_t kGpuCapCompute = 1ULL << 0;
inline constexpr std::uint64_t kGpuCapRender = 1ULL << 1;
inline constexpr std::uint64_t kGpuCapInfer = 1ULL << 2;
inline constexpr std::uint64_t kGpuCapHardwareDecode = 1ULL << 3;
inline constexpr std::uint64_t kGpuCapHardwareEncode = 1ULL << 4;

}  // namespace rookie::nle
