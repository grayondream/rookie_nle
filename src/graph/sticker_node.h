#pragma once

#include <memory>

#include "algorithm/backend_kind.h"
#include "graph/node.h"
#include "timeline/effect.h"
#include "timeline/frame_mapping.h"

namespace rookie::nle {

class StickerNode : public NodeBase {
public:
    StickerNode(NodeId id, Effect effect, FrameRange clip_range, PortDesc desc,
                FrameMapper mapper,
                AlgorithmBackendKind backend_kind = AlgorithmBackendKind::Auto);
    ~StickerNode() override;

    [[nodiscard]] NodeType type() const override {
        return NodeType::Sticker;
    }
    [[nodiscard]] PortDesc input_desc(int index) const override;
    [[nodiscard]] PortDesc output_desc(int index) const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;
    void execute(FrameContext& context) override;
    [[nodiscard]] ContentSignature content_signature() const override;

    [[nodiscard]] const Effect& effect() const noexcept {
        return effect_;
    }

private:
    struct Runtime;
    Effect effect_{};
    FrameRange clip_range_{};
    PortDesc desc_{};
    FrameMapper mapper_{};
    AlgorithmBackendKind backend_kind_{AlgorithmBackendKind::Auto};
    std::unique_ptr<Runtime> runtime_{};
};

}  // namespace rookie::nle
