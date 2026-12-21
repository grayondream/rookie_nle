#pragma once

#include <filesystem>
#include <memory>

#include "graph/node.h"
#include "media/video_codec.h"

namespace rookie::nle {

class EncoderNode : public NodeBase {
public:
    EncoderNode(NodeId id, OutputSpec spec, std::filesystem::path output_path,
                VideoEncodeOptions options = {});
    ~EncoderNode() override;

    [[nodiscard]] NodeType type() const override {
        return NodeType::Encoder;
    }
    [[nodiscard]] PortDesc input_desc(int index) const override;
    [[nodiscard]] PortDesc output_desc(int index) const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;
    void execute(FrameContext& context) override;
    [[nodiscard]] ContentSignature content_signature() const override;
    [[nodiscard]] base::Status finish();

    [[nodiscard]] const std::filesystem::path& output_path() const noexcept {
        return output_path_;
    }

private:
    struct Runtime;
    OutputSpec spec_{};
    PortDesc desc_{};
    std::filesystem::path output_path_{};
    VideoEncodeOptions options_{};
    std::unique_ptr<Runtime> runtime_{};
};

}  // namespace rookie::nle
