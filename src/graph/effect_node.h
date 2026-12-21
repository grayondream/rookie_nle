#pragma once

#include "graph/node.h"
#include "timeline/effect.h"
#include "timeline/frame_mapping.h"

namespace rookie::nle {

class EffectNode : public NodeBase {
public:
    EffectNode(NodeId id, Effect effect, FrameRange clip_range, PortDesc desc, FrameMapper mapper);

    [[nodiscard]] NodeType type() const override {
        return NodeType::Effect;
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
    Effect effect_{};
    FrameRange clip_range_{};
    PortDesc desc_{};
    FrameMapper mapper_{};
};

}  // namespace rookie::nle
