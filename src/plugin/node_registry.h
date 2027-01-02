#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "error/result.h"
#include "plugin/node_descriptor.h"

namespace rookie::nle {

class NodeRegistry {
public:
    base::Status register_descriptor(NodeDescriptor descriptor, std::string plugin_id = {});
    [[nodiscard]] base::Result<NodeDescriptor> descriptor(
        const std::string& type_id, std::optional<std::uint32_t> version = {}) const;
    [[nodiscard]] std::vector<NodeDescriptor> list(
        std::optional<NodeTier> tier = {}) const;
    void remove_plugin(const std::string& plugin_id);

private:
    struct Entry {
        NodeDescriptor descriptor{};
        std::string plugin_id{};
    };

    std::map<std::pair<std::string, std::uint32_t>, Entry> entries_{};
};

}  // namespace rookie::nle
