#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "graph/node.h"
#include "plugin/render_node.h"

namespace rookie::nle {

// Adapts a plugin RenderNode (batch API) to the INode single-frame graph
// execution interface. One instance is owned by exactly one ExecutionPlan.
class RenderNodeAdapter final : public NodeBase {
   public:
    RenderNodeAdapter(NodeId id, std::unique_ptr<RenderNode> render, NodeType node_type,
                      std::string type_id, std::uint32_t type_version,
                      std::vector<PortDesc> input_descs, PortDesc output_desc, GpuWorkDesc work);

    [[nodiscard]] NodeType type() const override {
        return node_type_;
    }
    [[nodiscard]] PortDesc input_desc(int index) const override;
    [[nodiscard]] PortDesc output_desc(int index) const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;
    void execute(FrameContext& context) override;
    base::Status execute_batch(std::vector<FrameContext>& contexts);
    [[nodiscard]] ContentSignature content_signature() const override;

    [[nodiscard]] const std::string& render_type_id() const noexcept {
        return type_id_;
    }
    [[nodiscard]] std::uint32_t type_version() const noexcept {
        return type_version_;
    }
    [[nodiscard]] RenderNode* render_node() const noexcept {
        return render_.get();
    }

   private:
    std::unique_ptr<RenderNode> render_{};
    NodeType node_type_{NodeType::Effect};
    std::string type_id_{};
    std::uint32_t type_version_{1};
    std::vector<PortDesc> input_descs_{};
    PortDesc output_desc_{};
    GpuWorkDesc work_{};
};

}  // namespace rookie::nle
