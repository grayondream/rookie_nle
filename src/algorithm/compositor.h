#pragma once

#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "algorithm/backend_kind.h"
#include "core/frame_data.h"
#include "error/result.h"
#include "timeline/effect.h"

namespace rookie::nle {

struct CompositorLayer {
    const FrameData* input{nullptr};
    float opacity{1.0F};
};

struct CompositorRequest {
    PortDesc output_desc{};
    std::vector<CompositorLayer> layers{};
};

class CompositorBackend {
public:
    virtual ~CompositorBackend() = default;
    [[nodiscard]] virtual std::string_view type_name() const noexcept = 0;
    [[nodiscard]] virtual base::Status composite(const CompositorRequest& request,
                                                 FrameData& output) = 0;
};

using CompositorBackendFactory = std::function<std::unique_ptr<CompositorBackend>()>;

struct TransitionRequest {
    const FrameData* previous{nullptr};
    const FrameData* next{nullptr};
    TransKind kind{TransKind::CrossDissolve};
    float progress{0.0F};
};

class TransitionRendererBackend {
public:
    virtual ~TransitionRendererBackend() = default;
    [[nodiscard]] virtual std::string_view type_name() const noexcept = 0;
    [[nodiscard]] virtual base::Status render(const TransitionRequest& request,
                                              FrameData& output) = 0;
};

using TransitionRendererBackendFactory =
    std::function<std::unique_ptr<TransitionRendererBackend>()>;

class Compositor {
public:
    Compositor();
    ~Compositor();
    Compositor(Compositor&&) noexcept;
    Compositor& operator=(Compositor&&) noexcept;
    Compositor(const Compositor&) = delete;
    Compositor& operator=(const Compositor&) = delete;

    static base::Result<Compositor> create(AlgorithmBackendKind kind =
                                               AlgorithmBackendKind::Auto);
    [[nodiscard]] base::Status composite(const CompositorRequest& request, FrameData& output);
    [[nodiscard]] AlgorithmBackendKind backend_kind() const noexcept {
        return backend_kind_;
    }

private:
    explicit Compositor(std::unique_ptr<CompositorBackend> backend,
                        AlgorithmBackendKind kind);
    std::unique_ptr<CompositorBackend> backend_{};
    AlgorithmBackendKind backend_kind_{AlgorithmBackendKind::Auto};
};

class TransitionRenderer {
public:
    TransitionRenderer();
    ~TransitionRenderer();
    TransitionRenderer(TransitionRenderer&&) noexcept;
    TransitionRenderer& operator=(TransitionRenderer&&) noexcept;
    TransitionRenderer(const TransitionRenderer&) = delete;
    TransitionRenderer& operator=(const TransitionRenderer&) = delete;

    static base::Result<TransitionRenderer> create(
        AlgorithmBackendKind kind = AlgorithmBackendKind::Auto);
    [[nodiscard]] base::Status render(const TransitionRequest& request, FrameData& output);
    [[nodiscard]] AlgorithmBackendKind backend_kind() const noexcept {
        return backend_kind_;
    }

private:
    explicit TransitionRenderer(std::unique_ptr<TransitionRendererBackend> backend,
                                AlgorithmBackendKind kind);
    std::unique_ptr<TransitionRendererBackend> backend_{};
    AlgorithmBackendKind backend_kind_{AlgorithmBackendKind::Auto};
};

[[nodiscard]] base::Status register_compositor_backend(AlgorithmBackendKind kind,
                                                       CompositorBackendFactory factory);
void unregister_compositor_backend(AlgorithmBackendKind kind) noexcept;
[[nodiscard]] bool has_compositor_backend(AlgorithmBackendKind kind =
                                              AlgorithmBackendKind::Auto);

[[nodiscard]] base::Status register_transition_renderer_backend(
    AlgorithmBackendKind kind, TransitionRendererBackendFactory factory);
void unregister_transition_renderer_backend(AlgorithmBackendKind kind) noexcept;
[[nodiscard]] bool has_transition_renderer_backend(
    AlgorithmBackendKind kind = AlgorithmBackendKind::Auto);

}  // namespace rookie::nle
