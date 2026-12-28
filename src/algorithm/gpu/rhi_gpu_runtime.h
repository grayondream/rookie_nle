#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "error/result.h"

namespace rookie::nle {

inline constexpr std::uint32_t kRhiImageEffectPushConstantBytes = 80;
inline constexpr std::uint32_t kRhiCompositorPushConstantBytes = 16;
inline constexpr std::uint32_t kRhiTransitionPushConstantBytes = 16;
inline constexpr std::uint32_t kRhiStickerPushConstantBytes = 48;

struct RhiBufferView {
    const std::uint8_t* data{nullptr};
    std::size_t size{0};
};

struct RhiComputeRequest {
    std::string shader_name{};
    std::uint32_t push_constant_size{0};
    const void* push_constants{nullptr};
    const std::uint8_t* input{nullptr};
    std::size_t input_size{0};
    std::vector<RhiBufferView> inputs{};
    std::uint8_t* output{nullptr};
    std::size_t output_size{0};
    std::uint32_t group_count_x{1};
    std::uint32_t group_count_y{1};
    std::uint32_t group_count_z{1};
};

class RhiGpuRuntime {
public:
    RhiGpuRuntime(const RhiGpuRuntime&) = delete;
    RhiGpuRuntime& operator=(const RhiGpuRuntime&) = delete;
    ~RhiGpuRuntime();

    [[nodiscard]] base::Status dispatch(const RhiComputeRequest& request);
    [[nodiscard]] base::Status ensure_shader(const std::string& shader_name,
                                             std::uint32_t push_constant_size);
    [[nodiscard]] const std::string& device_name() const noexcept;

private:
    struct Impl;
    explicit RhiGpuRuntime(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_{};

    friend base::Result<RhiGpuRuntime*> gpu_runtime();
};

[[nodiscard]] base::Result<RhiGpuRuntime*> gpu_runtime();
[[nodiscard]] bool gpu_runtime_available();
[[nodiscard]] std::string gpu_runtime_unavailable_reason();
[[nodiscard]] base::Result<std::string> resolve_gpu_shader_path(
    const std::string& shader_name);
[[nodiscard]] base::Result<std::string> resolve_gpu_shader_in_directories(
    const std::string& shader_name, const std::vector<std::string>& directories);

}  // namespace rookie::nle
