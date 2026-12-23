#pragma once

#include <functional>
#include <memory>
#include <string_view>

#include "algorithm/backend_kind.h"
#include "core/frame_data.h"
#include "error/result.h"
#include "timeline/effect.h"

namespace rookie::nle {

struct ImageEffectRequest {
    const FrameData* input{nullptr};
    PortDesc output_desc{};
    Effect effect{};
    FrameNumber timeline_frame{0};
};

class ImageEffectBackend {
public:
    virtual ~ImageEffectBackend() = default;
    [[nodiscard]] virtual std::string_view type_name() const noexcept = 0;
    [[nodiscard]] virtual base::Status apply(const ImageEffectRequest& request,
                                             FrameData& output) = 0;
};

using ImageEffectBackendFactory = std::function<std::unique_ptr<ImageEffectBackend>()>;

// Capability facade. Nodes only depend on this class and never on concrete backends.
class ImageEffect {
public:
    ImageEffect();
    ~ImageEffect();
    ImageEffect(ImageEffect&&) noexcept;
    ImageEffect& operator=(ImageEffect&&) noexcept;
    ImageEffect(const ImageEffect&) = delete;
    ImageEffect& operator=(const ImageEffect&) = delete;

    static base::Result<ImageEffect> create(EffectType type,
                                            AlgorithmBackendKind kind =
                                                AlgorithmBackendKind::Auto);

    [[nodiscard]] base::Status apply(const ImageEffectRequest& request, FrameData& output);
    [[nodiscard]] EffectType effect_type() const noexcept {
        return effect_type_;
    }
    [[nodiscard]] AlgorithmBackendKind backend_kind() const noexcept {
        return backend_kind_;
    }

private:
    ImageEffect(std::unique_ptr<ImageEffectBackend> backend, EffectType type,
                AlgorithmBackendKind kind);

    std::unique_ptr<ImageEffectBackend> backend_{};
    EffectType effect_type_{EffectType::Custom};
    AlgorithmBackendKind backend_kind_{AlgorithmBackendKind::Auto};
};

[[nodiscard]] base::Status register_image_effect_backend(
    EffectType type, AlgorithmBackendKind kind, ImageEffectBackendFactory factory);
void unregister_image_effect_backend(EffectType type, AlgorithmBackendKind kind) noexcept;
[[nodiscard]] bool has_image_effect_backend(EffectType type,
                                            AlgorithmBackendKind kind =
                                                AlgorithmBackendKind::Auto);

}  // namespace rookie::nle
