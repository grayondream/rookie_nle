#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>

#include "error/status.h"

namespace rookie::nle {

struct ResourceAdmissionConfig {
    std::uint64_t gpu_budget_bytes{512ULL * 1024ULL * 1024ULL};
    std::uint64_t cpu_budget_bytes{256ULL * 1024ULL * 1024ULL};
    std::chrono::milliseconds queue_timeout{5000};
    int max_prefetch_depth{4};
};

class ResourceAdmission {
public:
    explicit ResourceAdmission(ResourceAdmissionConfig config = {});

    [[nodiscard]] bool can_admit(std::uint64_t gpu_bytes, std::uint64_t cpu_bytes) const;
    [[nodiscard]] base::Status try_admit(std::uint64_t gpu_bytes, std::uint64_t cpu_bytes);
    void release(std::uint64_t gpu_bytes, std::uint64_t cpu_bytes);

    [[nodiscard]] std::uint64_t gpu_used() const;
    [[nodiscard]] std::uint64_t cpu_used() const;
    [[nodiscard]] std::uint64_t gpu_available() const;
    [[nodiscard]] std::uint64_t cpu_available() const;
    [[nodiscard]] int prefetch_depth() const;
    [[nodiscard]] const ResourceAdmissionConfig& config() const noexcept {
        return config_;
    }

private:
    [[nodiscard]] bool can_admit_locked(std::uint64_t gpu_bytes,
                                        std::uint64_t cpu_bytes) const;
    [[nodiscard]] int prefetch_depth_locked() const;

    ResourceAdmissionConfig config_{};
    mutable std::mutex mutex_{};
    std::uint64_t gpu_used_{0};
    std::uint64_t cpu_used_{0};
};

}  // namespace rookie::nle
