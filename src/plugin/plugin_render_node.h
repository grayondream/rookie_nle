#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "plugin/plugin_api.h"
#include "plugin/render_node.h"

namespace rookie::nle {

class PluginRenderNode final : public RenderNode {
   public:
    PluginRenderNode(std::string type_id, std::uint32_t type_version, RookieRenderOpsC ops);
    ~PluginRenderNode() override;

    PluginRenderNode(const PluginRenderNode&) = delete;
    PluginRenderNode& operator=(const PluginRenderNode&) = delete;

    base::Status prepare(const RenderPrepareContext& context) override;
    base::Status render_batch(RenderBatchContext& context) override;
    [[nodiscard]] ContentSignature content_signature() const override;
    [[nodiscard]] GpuWorkDesc gpu_work() const override;

   private:
    std::string type_id_{};
    std::uint32_t type_version_{1};
    RookieRenderOpsC ops_{};
    void* handle_{nullptr};
    RenderPrepareContext prepare_context_{};
    std::uint64_t signature_{0};
};

}  // namespace rookie::nle
