#include "algorithm/gpu/rhi_gpu_runtime.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <dlfcn.h>
#endif

#include "rhi_c.h"

namespace rookie::nle {
namespace {

constexpr std::uint64_t kWaitTimeoutNs = 2000000000ULL;

std::string last_rhi_error() {
    char buffer[512] = {};
    rhi_get_last_error(buffer, sizeof(buffer));
    return std::string(buffer);
}

base::Status rhi_status_error(base::ErrorCode code, std::string_view context,
                              rhi_status_t status) {
    return base::Status::errorf(code, "{} failed (rhi {}): {}", context,
                                static_cast<int>(status), last_rhi_error());
}

base::Status rhi_last_error_status(base::ErrorCode code, std::string_view context) {
    return base::Status::errorf(code, "{} failed: {}", context, last_rhi_error());
}

bool regular_file(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error;
}

std::string normalized_path(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error) {
        return path.lexically_normal().string();
    }
    return absolute.lexically_normal().string();
}

bool gpu_disabled_by_env() {
    const char* value = std::getenv("ROOKIE_NLE_DISABLE_GPU");
    if (value == nullptr) {
        return false;
    }
    const std::string_view text(value);
    return !text.empty() && text != "0";
}

std::optional<std::filesystem::path> library_directory() {
    static const char library_anchor = 0;
#if defined(_WIN32)
    HMODULE module = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           &library_anchor, &module) == 0 ||
        module == nullptr) {
        return std::nullopt;
    }
    std::vector<char> buffer(MAX_PATH);
    const DWORD length =
        GetModuleFileNameA(module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || static_cast<std::size_t>(length) >= buffer.size()) {
        return std::nullopt;
    }
    return std::filesystem::path(std::string(buffer.data(), length)).parent_path();
#elif defined(__unix__) || defined(__APPLE__)
    Dl_info info{};
    if (dladdr(&library_anchor, &info) != 0 && info.dli_fname != nullptr) {
        return std::filesystem::path(info.dli_fname).parent_path();
    }
    (void)library_anchor;
    return std::nullopt;
#else
    (void)library_anchor;
    return std::nullopt;
#endif
}

struct ShaderSpec {
    const char* name;
    std::uint32_t push_constant_size;
};

constexpr ShaderSpec kRuntimeShaders[] = {
    {"image_effect.hlsl", kRhiImageEffectPushConstantBytes},
    {"compositor.hlsl", kRhiCompositorPushConstantBytes},
    {"transition.hlsl", kRhiTransitionPushConstantBytes},
    {"sticker.hlsl", kRhiStickerPushConstantBytes},
};

struct ScopedRhiResource {
    explicit ScopedRhiResource(rhi_resource_t resource) : resource(resource) {}
    ~ScopedRhiResource() {
        if (resource != nullptr) {
            rhi_resource_destroy(resource);
        }
    }
    ScopedRhiResource(const ScopedRhiResource&) = delete;
    ScopedRhiResource& operator=(const ScopedRhiResource&) = delete;

    rhi_resource_t resource{nullptr};
};

}  // namespace

base::Result<std::string> resolve_gpu_shader_in_directories(
    const std::string& shader_name, const std::vector<std::string>& directories) {
    if (shader_name.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "shader name is empty");
    }
    std::vector<std::string> tried;
    tried.reserve(directories.size());
    for (const std::string& directory : directories) {
        const std::filesystem::path candidate =
            std::filesystem::path(directory) / shader_name;
        if (regular_file(candidate)) {
            return normalized_path(candidate);
        }
        tried.push_back(candidate.string());
    }
    std::string message = "shader '" + shader_name + "' was not found";
    if (!tried.empty()) {
        message += "; tried: ";
        for (std::size_t index = 0; index < tried.size(); ++index) {
            if (index != 0) {
                message += ", ";
            }
            message += tried[index];
        }
    }
    return base::Status::error(base::ErrorCode::kNotFound, message);
}

base::Result<std::string> resolve_gpu_shader_path(const std::string& shader_name) {
    if (shader_name.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "shader name is empty");
    }
    const char* env_dir = std::getenv("ROOKIE_NLE_SHADER_DIR");
    if (env_dir != nullptr && env_dir[0] != '\0') {
        const std::filesystem::path candidate =
            std::filesystem::path(env_dir) / shader_name;
        if (regular_file(candidate)) {
            return normalized_path(candidate);
        }
        return base::Status::errorf(
            base::ErrorCode::kNotFound,
            "shader '{}' was not found in ROOKIE_NLE_SHADER_DIR '{}'", shader_name,
            env_dir);
    }
    std::vector<std::string> directories;
    if (const std::optional<std::filesystem::path> library_dir = library_directory();
        library_dir.has_value()) {
        directories.push_back((*library_dir / "shaders").string());
    }
#ifdef ROOKIE_NLE_SHADER_DIR
    directories.emplace_back(ROOKIE_NLE_SHADER_DIR);
#endif
    return resolve_gpu_shader_in_directories(shader_name, directories);
}

struct RhiGpuRuntime::Impl {
    rhi_device_t device{nullptr};
    rhi_queue_t queue{nullptr};
    rhi_cmd_t command{nullptr};
    rhi_timeline_t timeline{nullptr};
    rhi_resource_t sampler{nullptr};
    std::uint32_t queue_type{RHI_QUEUE_GRAPHICS};
    std::uint64_t timeline_value{0};
    bool command_dirty{false};
    std::map<std::pair<std::string, std::uint32_t>, rhi_pipeline_t> pipelines{};
    std::string device_name{};
    mutable std::mutex mutex{};

    ~Impl() {
        destroy_all();
    }

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void destroy_all() {
        for (const auto& [key, pipeline] : pipelines) {
            (void)key;
            if (pipeline != nullptr) {
                rhi_pipeline_destroy(pipeline);
            }
        }
        pipelines.clear();
        if (command != nullptr) {
            rhi_cmd_destroy(command);
            command = nullptr;
        }
        if (timeline != nullptr) {
            rhi_timeline_destroy(timeline);
            timeline = nullptr;
        }
        if (queue != nullptr) {
            rhi_queue_destroy(queue);
            queue = nullptr;
        }
        if (sampler != nullptr) {
            rhi_resource_destroy(sampler);
            sampler = nullptr;
        }
        if (device != nullptr) {
            rhi_device_destroy(device);
            device = nullptr;
        }
        command_dirty = false;
        timeline_value = 0;
    }

    base::Result<rhi_pipeline_t> ensure_pipeline(const std::string& shader_path,
                                                 std::uint32_t push_constant_size) {
        const auto key = std::make_pair(shader_path, push_constant_size);
        if (const auto iterator = pipelines.find(key); iterator != pipelines.end()) {
            return iterator->second;
        }
        rhi_compute_pipeline_desc_t desc{};
        desc.struct_size = sizeof(desc);
        desc.compute_shader_path = shader_path.c_str();
        desc.push_constant_size = push_constant_size;
        desc.push_constant_stages =
            push_constant_size > 0 ? static_cast<std::uint32_t>(RHI_SHADER_STAGE_COMPUTE)
                                   : 0U;
        rhi_pipeline_t pipeline = rhi_compute_pipeline_create(device, &desc);
        if (pipeline == nullptr) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "failed to create compute pipeline for '{}': {}", shader_path,
                last_rhi_error());
        }
        pipelines.emplace(key, pipeline);
        return pipeline;
    }

    base::Status initialize() {
        rhi_device_desc_t device_desc{};
        device_desc.struct_size = sizeof(device_desc);
        device_desc.backend = RHI_BACKEND_AUTO;
        device_desc.flags = RHI_DEVICE_VALIDATION;
        device_desc.adapter_index = 0;
        device_desc.app_name = "rookie_nle";
        device = rhi_device_create(&device_desc);
        if (device == nullptr) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "failed to create RHI GPU device: {}", last_rhi_error());
        }
        const char* name = rhi_device_get_name(device);
        device_name = name != nullptr ? name : "";
        std::uint32_t selected_queue_type = RHI_QUEUE_COMPUTE;
        queue = rhi_queue_create(device, selected_queue_type);
        if (queue == nullptr) {
            selected_queue_type = RHI_QUEUE_GRAPHICS;
            queue = rhi_queue_create(device, selected_queue_type);
        }
        if (queue == nullptr) {
            const base::Status status =
                rhi_last_error_status(base::ErrorCode::kNotSupported,
                                      "RHI compute queue creation");
            destroy_all();
            return status;
        }
        queue_type = selected_queue_type;
        command = rhi_cmd_create(device, queue_type);
        if (command == nullptr) {
            const base::Status status =
                rhi_last_error_status(base::ErrorCode::kNotSupported,
                                      "RHI command creation");
            destroy_all();
            return status;
        }
        timeline = rhi_timeline_create(device, 0);
        if (timeline == nullptr) {
            const base::Status status =
                rhi_last_error_status(base::ErrorCode::kNotSupported,
                                      "RHI timeline creation");
            destroy_all();
            return status;
        }
        rhi_sampler_desc_t sampler_desc{};
        sampler_desc.struct_size = sizeof(sampler_desc);
        sampler_desc.min_filter = RHI_FILTER_LINEAR;
        sampler_desc.mag_filter = RHI_FILTER_LINEAR;
        sampler_desc.mip_filter = RHI_FILTER_NEAREST;
        sampler_desc.address_u = RHI_ADDRESS_CLAMP_TO_EDGE;
        sampler_desc.address_v = RHI_ADDRESS_CLAMP_TO_EDGE;
        sampler_desc.address_w = RHI_ADDRESS_CLAMP_TO_EDGE;
        sampler_desc.anisotropy = 1;
        sampler_desc.max_lod = 1.0F;
        sampler = rhi_sampler_create(device, &sampler_desc);
        if (sampler == nullptr) {
            const base::Status status =
                rhi_last_error_status(base::ErrorCode::kNotSupported,
                                      "RHI sampler creation");
            destroy_all();
            return status;
        }
        for (const ShaderSpec& spec : kRuntimeShaders) {
            auto shader_path = resolve_gpu_shader_path(spec.name);
            if (!shader_path.ok()) {
                const base::Status status = base::Status::errorf(
                    base::ErrorCode::kNotSupported,
                    "GPU runtime shader unavailable: {}",
                    shader_path.status().message());
                destroy_all();
                return status;
            }
            auto pipeline = ensure_pipeline(shader_path.value(), spec.push_constant_size);
            if (!pipeline.ok()) {
                const base::Status status =
                    base::Status::error(base::ErrorCode::kNotSupported,
                                        pipeline.status().message());
                destroy_all();
                return status;
            }
        }
        return base::Status::success();
    }

    base::Status reset_command() {
        if (!command_dirty) {
            return base::Status::success();
        }
        const rhi_status_t status = rhi_cmd_reset(command);
        if (status == RHI_OK) {
            command_dirty = false;
            return base::Status::success();
        }
        rhi_cmd_destroy(command);
        command = rhi_cmd_create(device, queue_type);
        command_dirty = false;
        if (command == nullptr) {
            return rhi_last_error_status(base::ErrorCode::kInternal,
                                         "RHI command recreation");
        }
        return base::Status::success();
    }

    void add_barrier(rhi_resource_t resource, std::uint32_t before_stage,
                     std::uint32_t before_access, std::uint32_t after_stage,
                     std::uint32_t after_access) {
        rhi_barrier_desc_t barrier{};
        barrier.struct_size = sizeof(barrier);
        barrier.before_stage_mask = before_stage;
        barrier.before_access_mask = before_access;
        barrier.after_stage_mask = after_stage;
        barrier.after_access_mask = after_access;
        barrier.layout = RHI_LAYOUT_UNDEFINED;
        barrier.resource = resource;
        rhi_cmd_barrier_enhanced(command, &barrier, 1);
    }

    base::Status dispatch(const RhiComputeRequest& request) {
        std::vector<RhiBufferView> input_views = request.inputs;
        if (input_views.empty() && request.input != nullptr && request.input_size > 0) {
            input_views.push_back(RhiBufferView{request.input, request.input_size});
        }
        if (request.shader_name.empty() || input_views.empty() ||
            request.output == nullptr || request.output_size == 0 ||
            request.group_count_x == 0 || request.group_count_y == 0 ||
            request.group_count_z == 0 ||
            request.push_constant_size > RHI_PIPELINE_PUSH_CONSTANT_MAX_SIZE ||
            (request.push_constant_size % 4U) != 0U ||
            (request.push_constant_size > 0 && request.push_constants == nullptr)) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "RHI compute request is invalid");
        }
        for (const RhiBufferView& view : input_views) {
            if (view.data == nullptr || view.size == 0) {
                return base::Status::error(base::ErrorCode::kInvalidArgument,
                                           "RHI compute request is invalid");
            }
        }
        const std::lock_guard<std::mutex> lock(mutex);
        if (device == nullptr || queue == nullptr || command == nullptr ||
            timeline == nullptr) {
            return base::Status::error(base::ErrorCode::kNotSupported,
                                       "RHI GPU runtime is not initialized");
        }
        auto shader_path = resolve_gpu_shader_path(request.shader_name);
        if (!shader_path.ok()) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported, "GPU shader unavailable: {}",
                shader_path.status().message());
        }
        auto pipeline = ensure_pipeline(shader_path.value(), request.push_constant_size);
        if (!pipeline.ok()) {
            return pipeline.status();
        }
        std::vector<std::unique_ptr<ScopedRhiResource>> input_guards;
        std::vector<rhi_resource_t> input_resources;
        input_guards.reserve(input_views.size());
        input_resources.reserve(input_views.size());
        for (const RhiBufferView& view : input_views) {
            rhi_buffer_desc_t buffer_desc{};
            buffer_desc.struct_size = sizeof(buffer_desc);
            buffer_desc.size = view.size;
            buffer_desc.usage = RHI_USAGE_STORAGE | RHI_USAGE_HOST_MAPPED;
            buffer_desc.memory_type = RHI_MEMORY_HOST_VISIBLE;
            rhi_resource_t input = rhi_buffer_create(device, &buffer_desc);
            if (input == nullptr) {
                return rhi_last_error_status(base::ErrorCode::kInternal,
                                             "RHI input buffer creation");
            }
            input_guards.push_back(std::make_unique<ScopedRhiResource>(input));
            input_resources.push_back(input);
        }
        rhi_buffer_desc_t output_desc{};
        output_desc.struct_size = sizeof(output_desc);
        output_desc.size = request.output_size;
        output_desc.usage = RHI_USAGE_STORAGE | RHI_USAGE_HOST_MAPPED;
        output_desc.memory_type = RHI_MEMORY_HOST_VISIBLE;
        rhi_resource_t output = rhi_buffer_create(device, &output_desc);
        if (output == nullptr) {
            return rhi_last_error_status(base::ErrorCode::kInternal,
                                         "RHI output buffer creation");
        }
        const ScopedRhiResource output_guard(output);
        for (std::size_t index = 0; index < input_views.size(); ++index) {
            void* mapped = nullptr;
            rhi_status_t status = rhi_buffer_map(input_resources[index], 0,
                                                 input_views[index].size, &mapped);
            if (status != RHI_OK) {
                return rhi_status_error(base::ErrorCode::kInternal,
                                        "RHI input buffer map", status);
            }
            std::memcpy(mapped, input_views[index].data, input_views[index].size);
            rhi_buffer_unmap(input_resources[index]);
        }

        base::Status reset_status = reset_command();
        if (!reset_status.ok()) {
            return reset_status;
        }
        rhi_status_t status = rhi_cmd_begin(command);
        if (status != RHI_OK) {
            return rhi_status_error(base::ErrorCode::kInternal,
                                    "RHI command begin", status);
        }
        command_dirty = true;
        for (rhi_resource_t resource : input_resources) {
            add_barrier(resource, RHI_STAGE_HOST, RHI_ACCESS_HOST_WRITE,
                        RHI_STAGE_COMPUTE_SHADER, RHI_ACCESS_SHADER_READ);
        }
        rhi_cmd_bind_pipeline(command, pipeline.value());
        for (std::size_t index = 0; index < input_resources.size(); ++index) {
            rhi_cmd_bind_buffer(command,
                                RHI_BINDING_SRV_SLOT(static_cast<std::uint32_t>(index)),
                                input_resources[index]);
        }
        rhi_cmd_bind_buffer(command, RHI_BINDING_UAV_SLOT(0), output);
        if (request.push_constant_size > 0) {
            rhi_cmd_push_constants(command, RHI_SHADER_STAGE_COMPUTE, 0,
                                   request.push_constant_size, request.push_constants);
        }
        rhi_cmd_dispatch(command, request.group_count_x, request.group_count_y,
                         request.group_count_z);
        add_barrier(output, RHI_STAGE_COMPUTE_SHADER, RHI_ACCESS_SHADER_WRITE,
                    RHI_STAGE_HOST, RHI_ACCESS_HOST_READ);
        status = rhi_cmd_end(command);
        if (status != RHI_OK) {
            return rhi_status_error(base::ErrorCode::kInternal,
                                    "RHI command end", status);
        }
        const std::uint64_t signal_value = ++timeline_value;
        status = rhi_queue_submit(queue, command, timeline, signal_value);
        if (status != RHI_OK) {
            return rhi_status_error(base::ErrorCode::kInternal,
                                    "RHI queue submit", status);
        }
        status = rhi_timeline_wait_timeout(timeline, signal_value, kWaitTimeoutNs);
        if (status != RHI_OK) {
            return rhi_status_error(base::ErrorCode::kInternal,
                                    "RHI compute wait", status);
        }
        void* mapped = nullptr;
        status = rhi_buffer_map(output, 0, request.output_size, &mapped);
        if (status != RHI_OK) {
            return rhi_status_error(base::ErrorCode::kInternal,
                                    "RHI output buffer map", status);
        }
        std::memcpy(request.output, mapped, request.output_size);
        rhi_buffer_unmap(output);
        return base::Status::success();
    }
};

namespace {

struct RuntimeCache {
    std::unique_ptr<RhiGpuRuntime> runtime{};
    bool attempted{false};
    std::string error{};
};

std::mutex& cache_mutex() {
    static std::mutex mutex;
    return mutex;
}

RuntimeCache& runtime_cache() {
    static RuntimeCache cache;
    return cache;
}

}  // namespace

RhiGpuRuntime::RhiGpuRuntime(std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}

RhiGpuRuntime::~RhiGpuRuntime() = default;

base::Status RhiGpuRuntime::dispatch(const RhiComputeRequest& request) {
    if (impl_ == nullptr) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   "RHI GPU runtime is not initialized");
    }
    return impl_->dispatch(request);
}

base::Status RhiGpuRuntime::ensure_shader(const std::string& shader_name,
                                          std::uint32_t push_constant_size) {
    if (impl_ == nullptr) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   "RHI GPU runtime is not initialized");
    }
    const std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->device == nullptr) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   "RHI GPU runtime is not initialized");
    }
    auto shader_path = resolve_gpu_shader_path(shader_name);
    if (!shader_path.ok()) {
        return base::Status::errorf(
            base::ErrorCode::kNotSupported, "GPU shader unavailable: {}",
            shader_path.status().message());
    }
    auto pipeline = impl_->ensure_pipeline(shader_path.value(), push_constant_size);
    if (!pipeline.ok()) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   pipeline.status().message());
    }
    return base::Status::success();
}

const std::string& RhiGpuRuntime::device_name() const noexcept {
    static const std::string empty;
    return impl_ != nullptr ? impl_->device_name : empty;
}

base::Result<RhiGpuRuntime*> gpu_runtime() {
    if (gpu_disabled_by_env()) {
        return base::Status::error(
            base::ErrorCode::kNotSupported,
            "GPU runtime is disabled by ROOKIE_NLE_DISABLE_GPU");
    }
    const std::lock_guard<std::mutex> lock(cache_mutex());
    RuntimeCache& cache = runtime_cache();
    if (!cache.attempted) {
        cache.attempted = true;
        auto impl = std::unique_ptr<RhiGpuRuntime::Impl>(new RhiGpuRuntime::Impl());
        const base::Status status = impl->initialize();
        if (status.ok()) {
            cache.runtime =
                std::unique_ptr<RhiGpuRuntime>(new RhiGpuRuntime(std::move(impl)));
        } else {
            cache.error = status.message();
        }
    }
    if (cache.runtime != nullptr) {
        return cache.runtime.get();
    }
    return base::Status::errorf(base::ErrorCode::kNotSupported,
                                "GPU runtime is unavailable: {}", cache.error);
}

bool gpu_runtime_available() {
    auto runtime = gpu_runtime();
    if (!runtime.ok()) {
        return false;
    }
    for (const ShaderSpec& spec : kRuntimeShaders) {
        if (!runtime.value()->ensure_shader(spec.name, spec.push_constant_size).ok()) {
            return false;
        }
    }
    return true;
}

std::string gpu_runtime_unavailable_reason() {
    auto runtime = gpu_runtime();
    if (runtime.ok()) {
        return {};
    }
    return runtime.status().message();
}

}  // namespace rookie::nle
