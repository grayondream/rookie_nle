#include "plugin/builtins.h"

#include "plugin/node_descriptor.h"

namespace rookie::nle {
namespace {

NodeTier map_tier(const NodeCatalogEntry& entry) {
    if (entry.category == "Field") {
        return NodeTier::Render;
    }
    return NodeTier::Render;
}

NodeDescriptor descriptor_from_catalog(const NodeCatalogEntry& entry) {
    NodeDescriptor descriptor;
    descriptor.type_id = entry.type;
    descriptor.version = entry.type_version;
    descriptor.tier = map_tier(entry);
    descriptor.display_name = entry.label;
    descriptor.category = entry.category;
    descriptor.inputs = entry.inputs;
    descriptor.outputs = entry.outputs;
    descriptor.params = entry.params;
    descriptor.resource_mask = 0;
    return descriptor;
}

}  // namespace

void register_builtin_nodes(NodeRegistry& registry) {
    for (const NodeCatalogEntry& entry : builtin_catalog_snapshot()) {
        (void)registry.register_descriptor(descriptor_from_catalog(entry), "builtin");
    }
}

}  // namespace rookie::nle
