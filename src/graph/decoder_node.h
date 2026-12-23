#pragma once

#include <filesystem>
#include <memory>

#include "graph/node.h"

namespace rookie::nle {

class DecoderNode : public NodeBase {
public:
    DecoderNode(NodeId id, MediaRef media, PortDesc output_desc,
                std::filesystem::path media_root = {});
    ~DecoderNode() override;

    [[nodiscard]] NodeType type() const override {
        return NodeType::Decoder;
    }
    [[nodiscard]] PortDesc input_desc(int index) const override;
    [[nodiscard]] PortDesc output_desc(int index) const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;
    void execute(FrameContext& context) override;
    [[nodiscard]] ContentSignature content_signature() const override;

    [[nodiscard]] const MediaRef& media() const noexcept {
        return media_;
    }

private:
    struct Runtime;
    MediaRef media_{};
    PortDesc output_desc_{};
    std::filesystem::path media_root_{};
    std::unique_ptr<Runtime> runtime_{};
};

}  // namespace rookie::nle
