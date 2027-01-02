#pragma once

#include <string>

namespace rookie::nle {

class NodeRegistry;

[[nodiscard]] std::string builtin_render_effect_type_id(const std::string& modifier_id);
[[nodiscard]] std::string builtin_render_transition_type_id(const std::string& transition_id);

// Registers the built-in render tier node descriptors and factories.
void register_builtin_render_nodes(NodeRegistry& registry);

}  // namespace rookie::nle
