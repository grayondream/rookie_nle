#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/node_resource.h"
#include "nle/types.h"

namespace rookie::nle {

struct NodeDescriptor {
    std::string type_id{};
    std::uint32_t version{1};
    NodeTier tier{NodeTier::Render};
    std::string display_name{};
    std::string category{};
    std::vector<std::string> tags{};
    std::vector<NodeSocketDescriptor> inputs{};
    std::vector<NodeSocketDescriptor> outputs{};
    std::vector<ParamDescriptor> params{};
    std::uint64_t resource_mask{0};
    bool deterministic{true};
    bool preview_supported{true};
    bool export_supported{true};
};

}  // namespace rookie::nle
