#include "schedule/resource_admission.h"

#include <algorithm>

namespace rookie::nle {

ResourceAdmission::ResourceAdmission(ResourceAdmissionConfig config)
    : config_(config) {}

bool ResourceAdmission::can_admit_locked(std::uint64_t gpu_bytes,
                                         std::uint64_t cpu_bytes) const {
    if (gpu_bytes > config_.gpu_budget_bytes || cpu_bytes > config_.cpu_budget_bytes) {
        return false;
    }
    return gpu_bytes <= config_.gpu_budget_bytes - gpu_used_ &&
           cpu_bytes <= config_.cpu_budget_bytes - cpu_used_;
}

bool ResourceAdmission::can_admit(std::uint64_t gpu_bytes, std::uint64_t cpu_bytes) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return can_admit_locked(gpu_bytes, cpu_bytes);
}

base::Status ResourceAdmission::try_admit(std::uint64_t gpu_bytes, std::uint64_t cpu_bytes) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!can_admit_locked(gpu_bytes, cpu_bytes)) {
        return base::Status::errorf(
            base::ErrorCode::kTimeout,
            "ResourceBusy: cannot admit gpu={} cpu={} (used gpu={} cpu={})", gpu_bytes,
            cpu_bytes, gpu_used_, cpu_used_);
    }
    gpu_used_ += gpu_bytes;
    cpu_used_ += cpu_bytes;
    return base::Status::success();
}

void ResourceAdmission::release(std::uint64_t gpu_bytes, std::uint64_t cpu_bytes) {
    const std::lock_guard<std::mutex> lock(mutex_);
    gpu_used_ = gpu_bytes >= gpu_used_ ? 0 : gpu_used_ - gpu_bytes;
    cpu_used_ = cpu_bytes >= cpu_used_ ? 0 : cpu_used_ - cpu_bytes;
}

std::uint64_t ResourceAdmission::gpu_used() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return gpu_used_;
}

std::uint64_t ResourceAdmission::cpu_used() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return cpu_used_;
}

std::uint64_t ResourceAdmission::gpu_available() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return config_.gpu_budget_bytes - gpu_used_;
}

std::uint64_t ResourceAdmission::cpu_available() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return config_.cpu_budget_bytes - cpu_used_;
}

int ResourceAdmission::prefetch_depth_locked() const {
    if (config_.max_prefetch_depth <= 0) {
        return 0;
    }
    const double gpu_ratio =
        config_.gpu_budget_bytes == 0
            ? 1.0
            : static_cast<double>(gpu_used_) / static_cast<double>(config_.gpu_budget_bytes);
    const double cpu_ratio =
        config_.cpu_budget_bytes == 0
            ? 1.0
            : static_cast<double>(cpu_used_) / static_cast<double>(config_.cpu_budget_bytes);
    const double ratio = std::max(gpu_ratio, cpu_ratio);
    if (ratio > 0.80) {
        return std::max(1, config_.max_prefetch_depth / 2);
    }
    return config_.max_prefetch_depth;
}

int ResourceAdmission::prefetch_depth() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return prefetch_depth_locked();
}

}  // namespace rookie::nle
