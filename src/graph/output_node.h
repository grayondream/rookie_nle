#pragma once

#include "graph/node.h"

namespace rookie::nle {

class OutputNode : public NodeBase {
public:
    OutputNode(NodeId id, OutputSpec spec);

    [[nodiscard]] NodeType type() const override {
        return NodeType::Output;
    }
    [[nodiscard]] PortDesc input_desc(int index) const override;
    [[nodiscard]] PortDesc output_desc(int index) const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;
    void execute(FrameContext& context) override;
    [[nodiscard]] ContentSignature content_signature() const override;

private:
    OutputSpec spec_{};
    PortDesc desc_{};
};

}  // namespace rookie::nle
