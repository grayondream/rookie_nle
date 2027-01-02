#include "plugin/builtins.h"

#include "algorithm/algorithm_registry.h"
#include "plugin/node_descriptor.h"
#include "plugin/render_builtins.h"
#include "plugin/task_builtins.h"

namespace rookie::nle {

std::unique_ptr<ClipCompiler> make_media_clip_compiler();
std::unique_ptr<ClipCompiler> make_nested_clip_compiler();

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

std::shared_ptr<NodeRegistry> default_builtin_node_registry() {
    auto registry = std::make_shared<NodeRegistry>();
    register_builtin_nodes(*registry);
    return registry;
}

void register_builtin_nodes(NodeRegistry& registry) {
    {
        NodeDescriptor descriptor;
        descriptor.type_id = "rookie.clip.media";
        descriptor.version = 1;
        descriptor.tier = NodeTier::Clip;
        descriptor.display_name = "Media Clip";
        descriptor.category = "Clip";
        descriptor.tags = {"clip"};
        descriptor.outputs = {NodeSocketDescriptor{"Out", SocketType::Media, false}};
        (void)registry.register_descriptor(std::move(descriptor), "builtin");
        (void)registry.register_clip_factory("rookie.clip.media", 1, &make_media_clip_compiler);
    }
    {
        NodeDescriptor descriptor;
        descriptor.type_id = "rookie.clip.nested_timeline";
        descriptor.version = 1;
        descriptor.tier = NodeTier::Clip;
        descriptor.display_name = "Nested Timeline Clip";
        descriptor.category = "Clip";
        descriptor.tags = {"clip"};
        descriptor.outputs = {NodeSocketDescriptor{"Out", SocketType::Media, false}};
        (void)registry.register_descriptor(std::move(descriptor), "builtin");
        (void)registry.register_clip_factory("rookie.clip.nested_timeline", 1,
                                             &make_nested_clip_compiler);
    }
    for (const NodeCatalogEntry& entry : builtin_catalog_snapshot()) {
        (void)registry.register_descriptor(descriptor_from_catalog(entry), "builtin");
    }
    for (const EffectDescriptor& effect : effect_catalog()) {
        NodeDescriptor descriptor;
        descriptor.type_id = effect.type_id.empty() ? effect_type_id(effect.type) : effect.type_id;
        descriptor.version = effect.type_version;
        descriptor.tier = NodeTier::Render;
        descriptor.display_name = effect.name;
        descriptor.category = "Effect";
        descriptor.tags = effect.tags;
        descriptor.inputs = {NodeSocketDescriptor{"In", SocketType::Media, false}};
        descriptor.outputs = {NodeSocketDescriptor{"Out", SocketType::Media, false}};
        descriptor.params = effect.params;
        descriptor.resource_mask = static_cast<std::uint64_t>(NodeResource::Gpu);
        (void)registry.register_descriptor(std::move(descriptor), "builtin");
    }
    for (const TransitionDescriptor& transition : transition_catalog()) {
        NodeDescriptor descriptor;
        descriptor.type_id =
            transition.type_id.empty() ? transition_type_id(transition.kind) : transition.type_id;
        descriptor.version = transition.type_version;
        descriptor.tier = NodeTier::Render;
        descriptor.display_name = transition.name;
        descriptor.category = "Transition";
        descriptor.tags = transition.tags;
        descriptor.inputs = {NodeSocketDescriptor{"Previous", SocketType::Media, false},
                             NodeSocketDescriptor{"Next", SocketType::Media, false}};
        descriptor.outputs = {NodeSocketDescriptor{"Out", SocketType::Media, false}};
        descriptor.params = transition.params;
        descriptor.resource_mask = static_cast<std::uint64_t>(NodeResource::Gpu);
        (void)registry.register_descriptor(std::move(descriptor), "builtin");
    }
    register_builtin_render_nodes(registry);
    register_builtin_tasks(registry);
}

}  // namespace rookie::nle
