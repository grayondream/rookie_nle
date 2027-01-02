#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "plugin/plugin_api.h"
#include "plugin/task_node.h"

namespace rookie::nle {

class PluginTaskNode final : public TaskNode {
   public:
    PluginTaskNode(std::string type_id, std::uint32_t type_version, RookieTaskOpsC ops);
    ~PluginTaskNode() override;

    base::Status execute(const TaskExecutionContext& context, TaskArtifact& output) override;
    void cancel() override;

   private:
    std::string type_id_{};
    std::uint32_t type_version_{1};
    RookieTaskOpsC ops_{};
    void* handle_{nullptr};
    std::atomic<bool> cancelled_{false};
};

}  // namespace rookie::nle
