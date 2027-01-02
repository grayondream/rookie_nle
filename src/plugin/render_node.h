#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/node_resource.h"
#include "error/result.h"
#include "graph/gpu_work.h"
#include "graph/node.h"
#include "media/video_codec.h"
#include "timeline/frame_mapping.h"
#include "timeline/timeline.h"

namespace rookie::nle {

struct RenderPrepareContext {
    NodeId id;
    std::string type_id;
    std::uint32_t type_version{1};
    FrameRange clip_range;
    FrameRange active_range;
    PortDesc output_desc;
    std::vector<PortDesc> input_descs;
    FrameMapper mapper;
    OutputSpec output_spec;
    ParamSet params;
    ProxyMode proxy_mode{ProxyMode::Original};
    std::filesystem::path media_root;
};

struct RenderBatchContext {
    FrameRange range;
    RenderMode mode{RenderMode::Preview};
    std::vector<std::vector<FrameData>> inputs;   // [input_port][frame_offset]
    std::vector<std::vector<FrameData>> outputs;  // [output_port][frame_offset]
    RenderReport* report{nullptr};
    std::function<bool()> cancelled;
};

class RenderNode {
   public:
    virtual ~RenderNode() = default;
    virtual base::Status prepare(const RenderPrepareContext& context) = 0;
    virtual base::Status render_batch(RenderBatchContext& context) = 0;
    [[nodiscard]] virtual ContentSignature content_signature() const = 0;
    [[nodiscard]] virtual GpuWorkDesc gpu_work() const = 0;
};

}  // namespace rookie::nle
