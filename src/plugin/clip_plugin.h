#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/frame_data.h"
#include "core/media_value.h"
#include "error/result.h"
#include "graph/gpu_work.h"
#include "timeline/frame_mapping.h"
#include "timeline/timeline.h"

namespace rookie::nle {

struct ClipCompileContext {
    const Timeline& timeline;
    const Clip& clip;
    FrameRange project_range;
    OutputSpec spec;
    FrameMapper mapper;
    ProxyMode proxy_mode{ProxyMode::Original};
    FrameMapping::Policy mapping_policy{FrameMapping::Policy::Nearest};
    std::filesystem::path media_root;
    std::function<base::Result<ResourceSlot>(TimelineId, FrameRange, FrameMapper)> compile_nested;
};

struct ClipGraphNodeSpec {
    NodeId id;
    std::string type_id;
    std::uint32_t type_version{1};
    ParamSet params;
    std::vector<ResourceSlot> inputs;
    std::optional<FrameRange> active_range;
};

struct ClipCompileResult {
    std::vector<ClipGraphNodeSpec> nodes;
    ResourceSlot root;
};

class ClipCompiler {
   public:
    virtual ~ClipCompiler() = default;
    virtual base::Result<ClipCompileResult> compile(const ClipCompileContext& context) const = 0;
};

}  // namespace rookie::nle
