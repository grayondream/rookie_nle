#include "plugin/builtins.h"

#include "plugin/builtin_descriptors.h"
#include "plugin/node_descriptor.h"
#include "plugin/render_builtins.h"
#include "plugin/task_builtins.h"

namespace rookie::nle {

std::unique_ptr<ClipCompiler> make_media_clip_compiler();
std::unique_ptr<ClipCompiler> make_nested_clip_compiler();

namespace {

NodeDescriptor descriptor_from_catalog(const NodeCatalogEntry& entry) {
    NodeDescriptor descriptor;
    descriptor.type_id = entry.type;
    descriptor.version = entry.type_version;
    descriptor.tier = entry.tier;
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
    struct ClipEntry {
        const char* type_id;
        const char* name;
        ClipCompilerFactory factory;
    };
    const ClipEntry clip_entries[] = {
        {"rookie.clip.media", "Media Clip", &make_media_clip_compiler},
        {"rookie.clip.nested_timeline", "Nested Timeline Clip", &make_nested_clip_compiler},
    };
    for (const ClipEntry& entry : clip_entries) {
        NodeDescriptor descriptor;
        descriptor.type_id = entry.type_id;
        descriptor.version = 1;
        descriptor.tier = NodeTier::Clip;
        descriptor.display_name = entry.name;
        descriptor.category = "Clip";
        descriptor.tags = {"clip"};
        descriptor.outputs = {NodeSocketDescriptor{"Out", SocketType::Media, false}};
        (void)registry.register_descriptor(std::move(descriptor), "builtin");
        (void)registry.register_clip_factory(entry.type_id, 1, entry.factory);
    }
    for (const NodeCatalogEntry& entry : builtin_catalog_snapshot()) {
        (void)registry.register_descriptor(descriptor_from_catalog(entry), "builtin");
    }
    for (const EffectDescriptor& effect : effect_catalog()) {
        (void)registry.register_descriptor(
            make_effect_descriptor(effect, effect_modifier_type_id(effect), effect.tags),
            "builtin");
    }
    for (const TransitionDescriptor& transition : transition_catalog()) {
        (void)registry.register_descriptor(
            make_transition_descriptor(transition, transition_modifier_type_id(transition),
                                       transition.tags),
            "builtin");
    }
    register_builtin_render_nodes(registry);
    register_builtin_tasks(registry);
}

}  // namespace rookie::nle
