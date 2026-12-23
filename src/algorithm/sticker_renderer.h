#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "algorithm/backend_kind.h"
#include "core/frame_data.h"
#include "error/result.h"

namespace rookie::nle {

struct StickerParams {
    float x{0.5F};
    float y{0.5F};
    float scale{0.3F};
    float opacity{1.0F};
    std::string color{"#ffffff"};
};

class StickerRendererBackend {
public:
    virtual ~StickerRendererBackend() = default;
    [[nodiscard]] virtual std::string_view type_name() const noexcept = 0;
    [[nodiscard]] virtual base::Status render(const FrameData& input,
                                              const StickerParams& params,
                                              FrameData& output) = 0;
};

using StickerRendererBackendFactory =
    std::function<std::unique_ptr<StickerRendererBackend>()>;

class StickerRenderer {
public:
    StickerRenderer();
    ~StickerRenderer();
    StickerRenderer(StickerRenderer&&) noexcept;
    StickerRenderer& operator=(StickerRenderer&&) noexcept;
    StickerRenderer(const StickerRenderer&) = delete;
    StickerRenderer& operator=(const StickerRenderer&) = delete;

    static base::Result<StickerRenderer> create(
        AlgorithmBackendKind kind = AlgorithmBackendKind::Auto);
    [[nodiscard]] base::Status render(const FrameData& input, const StickerParams& params,
                                      FrameData& output);
    [[nodiscard]] AlgorithmBackendKind backend_kind() const noexcept {
        return backend_kind_;
    }

private:
    explicit StickerRenderer(std::unique_ptr<StickerRendererBackend> backend,
                             AlgorithmBackendKind kind);
    std::unique_ptr<StickerRendererBackend> backend_{};
    AlgorithmBackendKind backend_kind_{AlgorithmBackendKind::Auto};
};

[[nodiscard]] base::Status register_sticker_renderer_backend(
    AlgorithmBackendKind kind, StickerRendererBackendFactory factory);
void unregister_sticker_renderer_backend(AlgorithmBackendKind kind) noexcept;
[[nodiscard]] bool has_sticker_renderer_backend(
    AlgorithmBackendKind kind = AlgorithmBackendKind::Auto);

}  // namespace rookie::nle
