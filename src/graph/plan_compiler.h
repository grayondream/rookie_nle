#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "error/result.h"
#include "graph/graph_builder.h"
#include "graph/plan.h"
#include "plugin/builtins.h"

namespace rookie::nle {

struct PlanKey {
    TimelineVersion timeline_version{0};
    FrameRange range{0, 0};
    OutputSpec output{};

    bool operator==(const PlanKey&) const noexcept = default;
};

struct PlanKeyHash {
    [[nodiscard]] std::size_t operator()(const PlanKey& key) const noexcept;
};

class PlanCompiler {
   public:
    explicit PlanCompiler(GraphBuilderOptions options = {}) : options_(std::move(options)) {
        if (!options_.registry) {
            options_.registry = default_builtin_node_registry();
        }
        builder_ = GraphBuilder(options_);
    }

    [[nodiscard]] base::Result<ExecutionPlan> compile(const Timeline& timeline,
                                                      const FrameRange& range,
                                                      const OutputSpec& spec) const;
    [[nodiscard]] base::Result<std::shared_ptr<const ExecutionPlan>> compile_cached(
        const Timeline& timeline, const FrameRange& range, const OutputSpec& spec) const;

    [[nodiscard]] const GraphBuilderOptions& builder_options() const noexcept {
        return options_;
    }

    void clear_cache() const;
    void invalidate_version(TimelineVersion version) const;

   private:
    GraphBuilder builder_{};
    GraphBuilderOptions options_{};
    mutable std::mutex cache_mutex_{};
    mutable std::unordered_map<PlanKey, std::shared_ptr<const ExecutionPlan>, PlanKeyHash> cache_{};
};

}  // namespace rookie::nle
