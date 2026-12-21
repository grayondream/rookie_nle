#pragma once

#include <optional>

#include "graph/node.h"
#include "timeline/frame_mapping.h"
#include "timeline/timeline.h"

namespace rookie::nle {

class ClipSourceNode : public NodeBase {
public:
    ClipSourceNode(NodeId id, Clip clip, FrameMapper mapper,
                   ProxyMode proxy_mode = ProxyMode::Original);

    [[nodiscard]] NodeType type() const override {
        return NodeType::ClipSource;
    }
    [[nodiscard]] PortDesc input_desc(int index) const override;
    [[nodiscard]] PortDesc output_desc(int index) const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;
    void execute(FrameContext& context) override;
    [[nodiscard]] ContentSignature content_signature() const override;
    [[nodiscard]] std::optional<ResourceLease> lease() const override;

    [[nodiscard]] const Clip& clip() const noexcept {
        return clip_;
    }
    [[nodiscard]] const FrameMapper& mapper() const noexcept {
        return mapper_;
    }
    [[nodiscard]] ProxyMode proxy_mode() const noexcept {
        return proxy_mode_;
    }

private:
    Clip clip_{};
    FrameMapper mapper_{};
    ProxyMode proxy_mode_{ProxyMode::Original};
    PortDesc output_desc_{};
};

}  // namespace rookie::nle
