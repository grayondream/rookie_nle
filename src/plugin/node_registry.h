#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "error/result.h"
#include "plugin/clip_plugin.h"
#include "plugin/node_descriptor.h"

namespace rookie::nle {

using ClipCompilerFactory = std::function<std::unique_ptr<ClipCompiler>()>;

class NodeRegistry {
   public:
    base::Status register_descriptor(NodeDescriptor descriptor, std::string plugin_id = {});
    [[nodiscard]] base::Result<NodeDescriptor> descriptor(
        const std::string& type_id, std::optional<std::uint32_t> version = {}) const;
    [[nodiscard]] std::vector<NodeDescriptor> list(std::optional<NodeTier> tier = {}) const;
    base::Status register_clip_factory(const std::string& type_id, std::uint32_t version,
                                       ClipCompilerFactory factory);
    [[nodiscard]] base::Result<std::unique_ptr<ClipCompiler>> create_clip_compiler(
        const std::string& type_id, std::optional<std::uint32_t> version = {}) const;
    void remove_plugin(const std::string& plugin_id);

   private:
    struct Entry {
        NodeDescriptor descriptor{};
        std::string plugin_id{};
    };

    std::map<std::pair<std::string, std::uint32_t>, Entry> entries_{};
    std::map<std::pair<std::string, std::uint32_t>, ClipCompilerFactory> clip_factories_{};
};

}  // namespace rookie::nle
