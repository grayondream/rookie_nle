#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "error/result.h"
#include "graph/edit_graph.h"
#include "plugin/node_registry.h"
#include "plugin/render_node.h"
#include "timeline/timeline.h"

namespace rookie::nle {

class RenderPrepareFactory {
   public:
    RenderPrepareFactory() = default;

    template <typename F>
    RenderPrepareFactory(F&& callable) {  // NOLINT
        using Fn = std::decay_t<F>;
        auto holder = std::make_shared<Fn>(std::forward<F>(callable));
        if constexpr (std::is_invocable_v<Fn&, NodeId, const std::string&, std::uint32_t,
                                          const RenderPrepareContext&>) {
            fn_ = [holder](
                      NodeId id, const std::string& type_id, std::uint32_t version,
                      const RenderPrepareContext& context) -> base::Result<std::shared_ptr<INode>> {
                return normalize((*holder)(id, type_id, version, context));
            };
        } else if constexpr (std::is_invocable_v<Fn&, const std::string&, std::uint32_t,
                                                 const RenderPrepareContext&>) {
            fn_ = [holder](
                      NodeId, const std::string& type_id, std::uint32_t version,
                      const RenderPrepareContext& context) -> base::Result<std::shared_ptr<INode>> {
                return normalize((*holder)(type_id, version, context));
            };
        } else if constexpr (std::is_invocable_v<Fn&, NodeId, const RenderPrepareContext&>) {
            fn_ = [holder](
                      NodeId id, const std::string&, std::uint32_t,
                      const RenderPrepareContext& context) -> base::Result<std::shared_ptr<INode>> {
                return normalize((*holder)(id, context));
            };
        } else if constexpr (std::is_invocable_v<Fn&, const RenderPrepareContext&>) {
            fn_ = [holder](
                      NodeId, const std::string&, std::uint32_t,
                      const RenderPrepareContext& context) -> base::Result<std::shared_ptr<INode>> {
                return normalize((*holder)(context));
            };
        } else {
            static_assert(std::is_invocable_v<Fn&, const RenderPrepareContext&>,
                          "RenderPrepareFactory callable has an unsupported signature");
        }
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(fn_);
    }

    base::Result<std::shared_ptr<INode>> operator()(NodeId id, const std::string& type_id,
                                                    std::uint32_t version,
                                                    const RenderPrepareContext& context) const {
        if (!fn_) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "render prepare factory is not configured");
        }
        return fn_(id, type_id, version, context);
    }

   private:
    template <typename R>
    static base::Result<std::shared_ptr<INode>> normalize(R&& result) {
        using T = std::decay_t<R>;
        if constexpr (std::is_same_v<T, base::Result<std::shared_ptr<INode>>>) {
            return std::forward<R>(result);
        } else if constexpr (std::is_same_v<T, base::Status>) {
            if (!result.ok()) {
                return result;
            }
            return base::Status::error(base::ErrorCode::kInternal,
                                       "render prepare factory returned no node");
        } else if constexpr (std::is_same_v<T, std::shared_ptr<INode>>) {
            if (!result) {
                return base::Status::error(base::ErrorCode::kInternal,
                                           "render prepare factory returned null");
            }
            return result;
        } else if constexpr (std::is_same_v<T, base::Result<std::unique_ptr<INode>>>) {
            if (!result.ok()) {
                return result.status();
            }
            return std::shared_ptr<INode>(std::move(result).value());
        } else {
            static_assert(std::is_same_v<T, base::Result<std::shared_ptr<INode>>>,
                          "unsupported RenderPrepareFactory return type");
        }
    }

    std::function<base::Result<std::shared_ptr<INode>>(NodeId, const std::string&, std::uint32_t,
                                                       const RenderPrepareContext&)>
        fn_{};
};

class NodeGroupCompiler {
   public:
    explicit NodeGroupCompiler(std::shared_ptr<NodeRegistry> registry);

    base::Result<ResourceSlot> compile_effect(const NodeGroup& group, const ResourceSlot& input,
                                              const PortDesc& input_desc,
                                              const PortDesc& output_desc,
                                              const RenderPrepareFactory& prepare_factory,
                                              EditGraph& graph) const;

   private:
    std::shared_ptr<NodeRegistry> registry_{};
};

}  // namespace rookie::nle
