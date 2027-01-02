#pragma once

#include <vector>

#include "nle/types.h"
#include "plugin/node_registry.h"

namespace rookie::nle {

std::vector<NodeCatalogEntry> builtin_catalog_snapshot();
void register_builtin_nodes(NodeRegistry& registry);

}  // namespace rookie::nle
