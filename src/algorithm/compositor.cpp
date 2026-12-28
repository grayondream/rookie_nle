#include "algorithm/compositor.h"

#include <map>
#include <mutex>
#include <utility>

#include "algorithm/cpu_compositor.h"
#include "algorithm/gpu/rhi_compositor_backend.h"
#include "algorithm/gpu/rhi_gpu_runtime.h"
#include "algorithm/gpu/rhi_transition_backend.h"

namespace rookie::nle {
namespace {

using CompositorFactories = std::map<AlgorithmBackendKind, CompositorBackendFactory>;
using TransitionFactories =
    std::map<AlgorithmBackendKind, TransitionRendererBackendFactory>;

std::mutex& registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

CompositorFactories& compositor_factories() {
    static CompositorFactories registry;
    return registry;
}

TransitionFactories& transition_factories() {
    static TransitionFactories registry;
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
        compositor_factories().try_emplace(
            AlgorithmBackendKind::CPU, []() -> std::unique_ptr<CompositorBackend> {
                return std::make_unique<CPUCompositorBackend>();
            });
        transition_factories().try_emplace(
            AlgorithmBackendKind::CPU, []() -> std::unique_ptr<TransitionRendererBackend> {
                return std::make_unique<CPUTransitionRendererBackend>();
            });
        compositor_factories().try_emplace(
            AlgorithmBackendKind::GPU, []() -> std::unique_ptr<CompositorBackend> {
                return std::make_unique<RhiCompositorBackend>();
            });
        transition_factories().try_emplace(
            AlgorithmBackendKind::GPU, []() -> std::unique_ptr<TransitionRendererBackend> {
                return std::make_unique<RhiTransitionRendererBackend>();
            });
    });
}

}  // namespace

Compositor::Compositor() = default;
Compositor::~Compositor() = default;
Compositor::Compositor(Compositor&&) noexcept = default;
Compositor& Compositor::operator=(Compositor&&) noexcept = default;
Compositor::Compositor(std::unique_ptr<CompositorBackend> backend, AlgorithmBackendKind kind)
    : backend_(std::move(backend)), backend_kind_(kind) {}

base::Result<Compositor> Compositor::create(AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    if (resolved == AlgorithmBackendKind::GPU) {
        auto runtime = gpu_runtime();
        if (!runtime.ok()) {
            return runtime.status();
        }
        const base::Status shader = runtime.value()->ensure_shader(
            "compositor.hlsl", kRhiCompositorPushConstantBytes);
        if (!shader.ok()) {
            return shader;
        }
    }
    CompositorBackendFactory factory;
    {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        const auto iterator = compositor_factories().find(resolved);
        if (iterator == compositor_factories().end()) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "compositor backend kind {} is not available",
                static_cast<int>(resolved));
        }
        factory = iterator->second;
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "compositor backend factory is empty");
    }
    auto backend = factory();
    if (backend == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "compositor backend factory returned null");
    }
    return Compositor(std::move(backend), resolved);
}

base::Status Compositor::composite(const CompositorRequest& request, FrameData& output) {
    if (backend_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "compositor is not initialized");
    }
    return backend_->composite(request, output);
}

TransitionRenderer::TransitionRenderer() = default;
TransitionRenderer::~TransitionRenderer() = default;
TransitionRenderer::TransitionRenderer(TransitionRenderer&&) noexcept = default;
TransitionRenderer& TransitionRenderer::operator=(TransitionRenderer&&) noexcept = default;
TransitionRenderer::TransitionRenderer(std::unique_ptr<TransitionRendererBackend> backend,
                                       AlgorithmBackendKind kind)
    : backend_(std::move(backend)), backend_kind_(kind) {}

base::Result<TransitionRenderer> TransitionRenderer::create(AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    if (resolved == AlgorithmBackendKind::GPU) {
        auto runtime = gpu_runtime();
        if (!runtime.ok()) {
            return runtime.status();
        }
        const base::Status shader = runtime.value()->ensure_shader(
            "transition.hlsl", kRhiTransitionPushConstantBytes);
        if (!shader.ok()) {
            return shader;
        }
    }
    TransitionRendererBackendFactory factory;
    {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        const auto iterator = transition_factories().find(resolved);
        if (iterator == transition_factories().end()) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "transition renderer backend kind {} is not available",
                static_cast<int>(resolved));
        }
        factory = iterator->second;
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "transition renderer backend factory is empty");
    }
    auto backend = factory();
    if (backend == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "transition renderer backend factory returned null");
    }
    return TransitionRenderer(std::move(backend), resolved);
}

base::Status TransitionRenderer::render(const TransitionRequest& request, FrameData& output) {
    if (backend_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "transition renderer is not initialized");
    }
    return backend_->render(request, output);
}

base::Status register_compositor_backend(AlgorithmBackendKind kind,
                                         CompositorBackendFactory factory) {
    if (kind == AlgorithmBackendKind::Auto) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "compositor backend kind 'auto' is not concrete");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "compositor backend factory is empty");
    }
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    compositor_factories()[kind] = std::move(factory);
    return base::Status::success();
}

void unregister_compositor_backend(AlgorithmBackendKind kind) noexcept {
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    compositor_factories().erase(kind);
}

bool has_compositor_backend(AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    if (resolved == AlgorithmBackendKind::GPU && !gpu_runtime_available()) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(registry_mutex());
    return compositor_factories().contains(resolved);
}

base::Status register_transition_renderer_backend(
    AlgorithmBackendKind kind, TransitionRendererBackendFactory factory) {
    if (kind == AlgorithmBackendKind::Auto) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "transition renderer backend kind 'auto' is not concrete");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "transition renderer backend factory is empty");
    }
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    transition_factories()[kind] = std::move(factory);
    return base::Status::success();
}

void unregister_transition_renderer_backend(AlgorithmBackendKind kind) noexcept {
    ensure_builtin_backends();
    const std::lock_guard<std::mutex> lock(registry_mutex());
    transition_factories().erase(kind);
}

bool has_transition_renderer_backend(AlgorithmBackendKind kind) {
    ensure_builtin_backends();
    const AlgorithmBackendKind resolved = resolve_kind(kind);
    if (resolved == AlgorithmBackendKind::GPU && !gpu_runtime_available()) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(registry_mutex());
    return transition_factories().contains(resolved);
}

}  // namespace rookie::nle
