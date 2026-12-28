#include "algorithm/sticker_renderer.h"

#include <map>
#include <mutex>
#include <utility>

#include "algorithm/cpu_sticker_renderer.h"
#include "algorithm/gpu/rhi_gpu_runtime.h"
#include "algorithm/gpu/rhi_sticker_backend.h"

namespace rookie::nle {
namespace {

using Factories = std::map<AlgorithmBackendKind, StickerRendererBackendFactory>;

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
        factories().try_emplace(
            AlgorithmBackendKind::CPU, []() -> std::unique_ptr<StickerRendererBackend> {
                return std::make_unique<CPUStickerRendererBackend>();
            });
        factories().try_emplace(
            AlgorithmBackendKind::GPU, []() -> std::unique_ptr<StickerRendererBackend> {
                return std::make_unique<RhiStickerRendererBackend>();
            });
    });
}

}  // namespace

StickerRenderer::StickerRenderer() = default;
StickerRenderer::~StickerRenderer() = default;
StickerRenderer::StickerRenderer(StickerRenderer&&) noexcept = default;
StickerRenderer& StickerRenderer::operator=(StickerRenderer&&) noexcept = default;
StickerRenderer::StickerRenderer(std::unique_ptr<StickerRendererBackend> backend,
                                 AlgorithmBackendKind kind)
    : backend_(std::move(backend)), backend_kind_(kind) {}

base::Result<StickerRenderer> StickerRenderer::create(AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    if (resolved == AlgorithmBackendKind::GPU) {
        auto runtime = gpu_runtime();
        if (!runtime.ok()) {
            return runtime.status();
        }
        const base::Status shader = runtime.value()->ensure_shader(
            "sticker.hlsl", kRhiStickerPushConstantBytes);
        if (!shader.ok()) {
            return shader;
        }
    }
    StickerRendererBackendFactory factory;
    {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        const auto iterator = factories().find(resolved);
        if (iterator == factories().end()) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "sticker renderer backend kind {} is not available",
                static_cast<int>(resolved));
        }
        factory = iterator->second;
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "sticker renderer backend factory is empty");
    }
    auto backend = factory();
    if (backend == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "sticker renderer backend factory returned null");
    }
    return StickerRenderer(std::move(backend), resolved);
}

base::Status StickerRenderer::render(const FrameData& input, const StickerParams& params,
                                     FrameData& output) {
    if (backend_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "sticker renderer is not initialized");
    }
    return backend_->render(input, params, output);
}

base::Status register_sticker_renderer_backend(AlgorithmBackendKind kind,
                                               StickerRendererBackendFactory factory) {
    if (kind == AlgorithmBackendKind::Auto) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "sticker renderer backend kind 'auto' is not concrete");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "sticker renderer backend factory is empty");
    }
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    factories()[kind] = std::move(factory);
    return base::Status::success();
}

void unregister_sticker_renderer_backend(AlgorithmBackendKind kind) noexcept {
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    factories().erase(kind);
}

bool has_sticker_renderer_backend(AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    if (resolved == AlgorithmBackendKind::GPU && !gpu_runtime_available()) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(registry_mutex());
    return factories().contains(resolved);
}

}  // namespace rookie::nle
