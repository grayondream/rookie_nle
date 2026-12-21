#pragma once

#include "graph/node.h"

namespace rookie::nle {

enum class ConvertReason {
    Format,
    Scale,
    Timebase,
    Combined,
};

class ConvertNode : public NodeBase {
public:
    ConvertNode(NodeId id, PortDesc input_desc, PortDesc output_desc, ConvertReason reason);

    [[nodiscard]] NodeType type() const override {
        return NodeType::Convert;
    }
    [[nodiscard]] PortDesc input_desc(int index) const override;
    [[nodiscard]] PortDesc output_desc(int index) const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;
    void execute(FrameContext& context) override;
    [[nodiscard]] ContentSignature content_signature() const override;

    [[nodiscard]] ConvertReason reason() const noexcept {
        return reason_;
    }

private:
    PortDesc input_desc_{};
    PortDesc output_desc_{};
    ConvertReason reason_{ConvertReason::Format};
};

}  // namespace rookie::nle
