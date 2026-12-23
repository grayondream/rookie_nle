#pragma once

#include <memory>
#include <vector>

#include "algorithm/backend_kind.h"
#include "graph/node.h"
#include "timeline/effect.h"
#include "timeline/frame_mapping.h"

namespace rookie::nle {

struct CompositeLayer {
    FrameRange active_range{0, 0};
    int layer{0};
    float opacity{1.0F};

    bool operator==(const CompositeLayer&) const noexcept = default;
};

struct CompositeTransition {
    int from_port{0};
    int to_port{1};
    TransKind kind{TransKind::CrossDissolve};
    FrameRange mix_range{0, 0};

    bool operator==(const CompositeTransition&) const noexcept = default;
};

class CompositeNode : public NodeBase {
public:
    CompositeNode(NodeId id, PortDesc output_desc, FrameMapper mapper, int input_count,
                  AlgorithmBackendKind backend_kind = AlgorithmBackendKind::Auto);
    ~CompositeNode() override;

    void set_layer(int port, CompositeLayer layer);
    void add_transition(CompositeTransition transition);
    void set_layer_stack(bool value) noexcept {
        layer_stack_ = value;
    }

    [[nodiscard]] const std::vector<CompositeLayer>& layers() const noexcept {
        return layers_;
    }
    [[nodiscard]] const std::vector<CompositeTransition>& transitions() const noexcept {
        return transitions_;
    }
    [[nodiscard]] bool is_layer_stack() const noexcept {
        return layer_stack_;
    }

    [[nodiscard]] NodeType type() const override {
        return NodeType::Composite;
    }
    [[nodiscard]] PortDesc input_desc(int index) const override;
    [[nodiscard]] PortDesc output_desc(int index) const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;
    void execute(FrameContext& context) override;
    [[nodiscard]] ContentSignature content_signature() const override;

private:
    struct Runtime;
    PortDesc output_desc_{};
    FrameMapper mapper_{};
    std::vector<CompositeLayer> layers_{};
    std::vector<CompositeTransition> transitions_{};
    bool layer_stack_{false};
    AlgorithmBackendKind backend_kind_{AlgorithmBackendKind::Auto};
    std::unique_ptr<Runtime> runtime_{};
};

}  // namespace rookie::nle
