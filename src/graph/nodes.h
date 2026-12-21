#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "graph/node.h"
#include "timeline/effect.h"
#include "timeline/frame_mapping.h"
#include "timeline/timeline.h"

namespace rookie::nle {

[[nodiscard]] std::size_t frame_byte_size(const PortDesc& desc) noexcept;

class ClipSourceNode : public NodeBase {
public:
    ClipSourceNode(NodeId id, Clip clip, FrameMapper mapper,
                   ProxyMode proxy_mode = ProxyMode::Original);
    ~ClipSourceNode() override;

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
    struct DecoderState;
    [[nodiscard]] bool try_decode_frame(const MediaRef& media, FrameNumber source_frame,
                                        FrameData& data) const;

    Clip clip_{};
    FrameMapper mapper_{};
    ProxyMode proxy_mode_{ProxyMode::Original};
    PortDesc output_desc_{};
    mutable std::unique_ptr<DecoderState> decoder_state_{};
};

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
    CompositeNode(NodeId id, PortDesc output_desc, FrameMapper mapper, int input_count);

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
    PortDesc output_desc_{};
    FrameMapper mapper_{};
    std::vector<CompositeLayer> layers_{};
    std::vector<CompositeTransition> transitions_{};
    bool layer_stack_{false};
};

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
