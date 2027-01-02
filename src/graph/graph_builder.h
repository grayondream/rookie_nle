#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <utility>

#include "error/result.h"
#include "graph/edit_graph.h"
#include "media/video_codec.h"
#include "plugin/node_registry.h"
#include "timeline/frame_mapping.h"
#include "timeline/timeline.h"

namespace rookie::nle {

struct GraphBuilderOptions {
    FrameMapping::Policy mapping_policy{FrameMapping::Policy::Nearest};
    ProxyMode proxy_mode{ProxyMode::Original};
    std::size_t max_inline_nodes{2000};
    int max_nested_depth{4};
    std::function<const Timeline*(TimelineId)> nested_resolver{};
    std::filesystem::path encode_output_path{};
    VideoEncodeOptions encode_options{};
    std::filesystem::path media_root{};
    std::shared_ptr<NodeRegistry> registry{};
};

class GraphBuilder {
   public:
    explicit GraphBuilder(GraphBuilderOptions options = {}) : options_(std::move(options)) {}

    [[nodiscard]] base::Result<std::shared_ptr<EditGraph>> build(const Timeline& timeline,
                                                                 const FrameRange& output_range,
                                                                 const OutputSpec& spec) const;

   private:
    GraphBuilderOptions options_{};
};

}  // namespace rookie::nle
