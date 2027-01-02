#pragma once

#include <memory>
#include <vector>

#include "nle/types.h"
#include "plugin/node_registry.h"

namespace rookie::nle {

std::vector<NodeCatalogEntry> builtin_catalog_snapshot();
void register_builtin_nodes(NodeRegistry& registry);

[[nodiscard]] std::shared_ptr<NodeRegistry> default_builtin_node_registry();

}  // namespace rookie::nle
