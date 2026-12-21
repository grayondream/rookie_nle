#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <utility>

#include "error/result.h"
#include "graph/edit_graph.h"
#include "timeline/frame_mapping.h"
#include "timeline/timeline.h"

namespace rookie::nle {

struct GraphBuilderOptions {
    FrameMapping::Policy mapping_policy{FrameMapping::Policy::Nearest};
    ProxyMode proxy_mode{ProxyMode::Original};
    std::size_t max_inline_nodes{2000};
    int max_nested_depth{4};
    std::function<const Timeline*(TimelineId)> nested_resolver{};
};

class GraphBuilder {
public:
    explicit GraphBuilder(GraphBuilderOptions options = {}) : options_(std::move(options)) {}

    [[nodiscard]] base::Result<std::shared_ptr<EditGraph>> build(
        const Timeline& timeline, const FrameRange& output_range,
        const OutputSpec& spec) const;

private:
    GraphBuilderOptions options_{};
};

}  // namespace rookie::nle
