#include "algorithm/image_effect.h"

#include <map>
#include <mutex>
#include <utility>

#include "algorithm/cpu_image_effect.h"
#include "algorithm/gpu/rhi_gpu_runtime.h"
#include "algorithm/gpu/rhi_image_effect_backend.h"

namespace rookie::nle {
namespace {

using RegistryKey = std::pair<EffectType, AlgorithmBackendKind>;
using Factories = std::map<RegistryKey, ImageEffectBackendFactory>;

std::mutex& registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

Factories& factories() {
    static Factories registry;
    return registry;
}

std::once_flag& builtin_once() {
    static std::once_flag once;
    return once;
}

AlgorithmBackendKind resolve_kind(AlgorithmBackendKind kind) {
    return kind == AlgorithmBackendKind::Auto ? AlgorithmBackendKind::GPU : kind;
}

void ensure_builtin_backends() {
    std::call_once(builtin_once(), []() {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        for (const EffectType type :
             {EffectType::Blur, EffectType::Brightness, EffectType::Contrast,
              EffectType::Saturation, EffectType::Invert}) {
            factories()[RegistryKey{type, AlgorithmBackendKind::CPU}] = [type]() {
                return std::unique_ptr<ImageEffectBackend>(
                    std::make_unique<CPUImageEffectBackend>(type));
            };
        }
        for (const EffectType type :
             {EffectType::Blur, EffectType::Brightness, EffectType::Contrast,
              EffectType::Saturation, EffectType::Invert, EffectType::ColorConvert,
              EffectType::Scale, EffectType::Rotate, EffectType::Grayscale,
              EffectType::Starlight}) {
            factories()[RegistryKey{type, AlgorithmBackendKind::GPU}] = [type]() {
                return std::unique_ptr<ImageEffectBackend>(
                    std::make_unique<RhiImageEffectBackend>(type));
            };
        }
    });
}

}  // namespace

ImageEffect::ImageEffect() = default;
ImageEffect::~ImageEffect() = default;
ImageEffect::ImageEffect(ImageEffect&&) noexcept = default;
ImageEffect& ImageEffect::operator=(ImageEffect&&) noexcept = default;

ImageEffect::ImageEffect(std::unique_ptr<ImageEffectBackend> backend, EffectType type,
                         AlgorithmBackendKind kind)
    : backend_(std::move(backend)), effect_type_(type), backend_kind_(kind) {}

base::Result<ImageEffect> ImageEffect::create(EffectType type, AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    if (resolved == AlgorithmBackendKind::GPU) {
        auto runtime = gpu_runtime();
        if (!runtime.ok()) {
            return runtime.status();
        }
        const base::Status shader =
            runtime.value()->ensure_shader("image_effect.hlsl",
                                           kRhiImageEffectPushConstantBytes);
        if (!shader.ok()) {
            return shader;
        }
    }
    ImageEffectBackendFactory factory;
    {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        const auto iterator = factories().find(RegistryKey{type, resolved});
        if (iterator == factories().end()) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "image effect backend is not available for effect type {}",
                static_cast<int>(type));
        }
        factory = iterator->second;
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "image effect backend factory is empty");
    }
    std::unique_ptr<ImageEffectBackend> backend = factory();
    if (backend == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "image effect backend factory returned null");
    }
    return ImageEffect(std::move(backend), type, resolved);
}

base::Status ImageEffect::apply(const ImageEffectRequest& request, FrameData& output) {
    if (backend_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "image effect processor is not initialized");
    }
    if (request.input == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "image effect input is missing");
    }
    return backend_->apply(request, output);
}

base::Status register_image_effect_backend(EffectType type, AlgorithmBackendKind kind,
                                           ImageEffectBackendFactory factory) {
    if (kind == AlgorithmBackendKind::Auto) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "image effect backend kind 'auto' is not concrete");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "image effect backend factory is empty");
    }
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    factories()[RegistryKey{type, kind}] = std::move(factory);
    return base::Status::success();
}

void unregister_image_effect_backend(EffectType type, AlgorithmBackendKind kind) noexcept {
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    factories().erase(RegistryKey{type, kind});
}

bool has_image_effect_backend(EffectType type, AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    if (resolved == AlgorithmBackendKind::GPU && !gpu_runtime_available()) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(registry_mutex());
    return factories().contains(RegistryKey{type, resolved});
}

}  // namespace rookie::nle
