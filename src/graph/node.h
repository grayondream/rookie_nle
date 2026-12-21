#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/signature.h"
#include "error/result.h"
#include "graph/gpu_work.h"
#include "graph/resource_lease.h"
#include "timeline/media.h"

namespace rookie::nle {

enum class NodeType {
    ClipSource,
    Decoder,
    Encoder,
    Effect,
    Composite,
    Convert,
    Output,
};

enum class RenderMode {
    Preview,
    Export,
};

enum class ErrorCategory {
    Fatal,
    Clip,
    Frame,
    Resource,
    Cancelled,
};

struct RenderError {
    ErrorCategory category{ErrorCategory::Frame};
    base::ErrorCode code{base::ErrorCode::kInternal};
    std::string message{};
    FrameNumber frame{0};
    NodeId node{};

    bool operator==(const RenderError&) const noexcept = default;
};

struct RenderReport {
    bool cancelled{false};
    bool strict_mode{false};
    FrameNumber completed_frames{0};
    FrameNumber skipped_frames{0};
    std::uint64_t output_hash{14695981039346656037ULL};
    std::vector<RenderError> errors{};
};

enum class ProgressState {
    Queued,
    Running,
    Paused,
    Completed,
    Cancelled,
    Failed,
};

struct Progress {
    ProgressState state{ProgressState::Running};
    FrameNumber frame{0};
    FrameNumber total{0};
    std::string message{};
};

using ProgressCallback = std::function<void(const Progress&)>;

struct FrameData {
    PortDesc desc{};
    std::vector<std::uint8_t> bytes{};
    FrameNumber source_frame{0};
    bool transparent{false};
    ContentSignature content_signature{};

    bool operator==(const FrameData&) const noexcept = default;
};

class FrameSink {
public:
    virtual ~FrameSink() = default;
    virtual base::Status write(FrameNumber frame, const FrameData& data,
                               const OutputSpec& spec) = 0;
};

struct FrameContext {
    FrameNumber frame{0};
    Rational timebase{30, 1};
    RenderMode mode{RenderMode::Preview};
    bool cancelled{false};
    bool strict_mode{false};
    bool first_frame{false};
    bool final_frame{false};
    OutputSpec output_spec{};
    FrameSink* sink{nullptr};
    RenderReport* report{nullptr};
    std::unordered_map<ResourceSlot, FrameData, ResourceSlotHash> slots{};

    [[nodiscard]] const FrameData* input(const ResourceSlot& slot) const;
    void set_output(const ResourceSlot& slot, FrameData data);
    void record_error(ErrorCategory category, base::ErrorCode code, std::string message,
                      NodeId node);
};

class INode {
public:
    virtual ~INode() = default;

    [[nodiscard]] virtual NodeType type() const = 0;
    [[nodiscard]] virtual NodeId id() const = 0;
    [[nodiscard]] virtual int input_count() const = 0;
    [[nodiscard]] virtual int output_count() const = 0;
    [[nodiscard]] virtual PortDesc input_desc(int index) const = 0;
    [[nodiscard]] virtual PortDesc output_desc(int index) const = 0;

    [[nodiscard]] virtual GpuWorkDesc gpu_work() const = 0;
    virtual void execute(FrameContext& context) = 0;
    virtual void reset() {}

    [[nodiscard]] virtual bool can_fuse_with(const INode& other) const {
        (void)other;
        return false;
    }

    [[nodiscard]] virtual base::Status bind_input(int port, const ResourceSlot& slot) = 0;
    [[nodiscard]] virtual std::vector<ResourceSlot> input_slots() const = 0;
    [[nodiscard]] virtual ContentSignature content_signature() const = 0;
    [[nodiscard]] virtual std::optional<ResourceLease> lease() const {
        return std::nullopt;
    }
};

class NodeBase : public INode {
public:
    NodeBase(NodeId id, int input_count);

    [[nodiscard]] NodeId id() const override {
        return id_;
    }

    [[nodiscard]] int input_count() const override {
        return static_cast<int>(inputs_.size());
    }

    [[nodiscard]] int output_count() const override {
        return 1;
    }

    [[nodiscard]] base::Status bind_input(int port, const ResourceSlot& slot) override;
    [[nodiscard]] std::vector<ResourceSlot> input_slots() const override {
        return inputs_;
    }

protected:
    [[nodiscard]] const FrameData* fetch_input(const FrameContext& context, int port) const;
    void store_output(FrameContext& context, FrameData data) const;

    NodeId id_{};
    std::vector<ResourceSlot> inputs_{};
};

}  // namespace rookie::nle
