#include "plugin/node_registry.h"

#include <algorithm>
#include <set>
#include <utility>

namespace rookie::nle {
namespace {

base::Status validate_descriptor(const NodeDescriptor& descriptor) {
    if (descriptor.type_id.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "node type id is empty");
    }
    if (descriptor.version == 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "node type version must be positive");
    }
    std::set<std::string> input_names;
    for (const NodeSocketDescriptor& input : descriptor.inputs) {
        if (input.name.empty()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "node input port name is empty");
        }
        if (!input_names.insert(input.name).second) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "duplicate node input port: " + input.name);
        }
    }
    std::set<std::string> output_names;
    for (const NodeSocketDescriptor& output : descriptor.outputs) {
        if (output.name.empty()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "node output port name is empty");
        }
        if (!output_names.insert(output.name).second) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "duplicate node output port: " + output.name);
        }
    }
    std::set<std::string> param_names;
    for (const ParamDescriptor& param : descriptor.params) {
        if (param.id.empty()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "node parameter id is empty");
        }
        if (!param_names.insert(param.id).second) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "duplicate node parameter: " + param.id);
        }
        bool matches = false;
        switch (param.type) {
            case ParamValueType::Int:
                matches = std::holds_alternative<std::int64_t>(param.default_value);
                break;
            case ParamValueType::Float:
                matches = std::holds_alternative<float>(param.default_value);
                break;
            case ParamValueType::Bool:
                matches = std::holds_alternative<bool>(param.default_value);
                break;
            case ParamValueType::String:
                matches = std::holds_alternative<std::string>(param.default_value);
                break;
        }
        if (!matches) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "parameter default type mismatch: " + param.id);
        }
    }
    return base::Status::success();
}

}  // namespace

base::Status NodeRegistry::register_descriptor(NodeDescriptor descriptor, std::string plugin_id) {
    const base::Status valid = validate_descriptor(descriptor);
    if (!valid.ok()) {
        return valid;
    }
    const auto key = std::make_pair(descriptor.type_id, descriptor.version);
    if (entries_.contains(key)) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   "node type already registered: " + descriptor.type_id);
    }
    entries_.emplace(key, Entry{std::move(descriptor), std::move(plugin_id)});
    return base::Status::success();
}

base::Result<NodeDescriptor> NodeRegistry::descriptor(const std::string& type_id,
                                                      std::optional<std::uint32_t> version) const {
    if (type_id.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "node type id is empty");
    }
    if (version.has_value()) {
        const auto iterator = entries_.find({type_id, *version});
        if (iterator == entries_.end()) {
            return base::Status::error(base::ErrorCode::kNotFound,
                                       "node type not registered: " + type_id);
        }
        return iterator->second.descriptor;
    }
    const auto iterator = entries_.lower_bound({type_id, 0});
    if (iterator == entries_.end() || iterator->first.first != type_id) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "node type not registered: " + type_id);
    }
    auto best = iterator;
    for (auto current = iterator; current != entries_.end() && current->first.first == type_id;
         ++current) {
        if (current->first.second > best->first.second) {
            best = current;
        }
    }
    return best->second.descriptor;
}

std::vector<NodeDescriptor> NodeRegistry::list(std::optional<NodeTier> tier) const {
    std::vector<NodeDescriptor> result;
    result.reserve(entries_.size());
    for (const auto& [key, entry] : entries_) {
        (void)key;
        if (tier.has_value() && entry.descriptor.tier != *tier) {
            continue;
        }
        result.push_back(entry.descriptor);
    }
    std::sort(result.begin(), result.end(),
              [](const NodeDescriptor& lhs, const NodeDescriptor& rhs) {
                  if (lhs.type_id != rhs.type_id) {
                      return lhs.type_id < rhs.type_id;
                  }
                  return lhs.version < rhs.version;
              });
    return result;
}

base::Status NodeRegistry::register_clip_factory(const std::string& type_id, std::uint32_t version,
                                                 ClipCompilerFactory factory) {
    const auto resolved = this->descriptor(type_id, version);
    if (!resolved.ok()) {
        return resolved.status();
    }
    if (resolved.value().tier != NodeTier::Clip) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "clip factory requires a Clip tier descriptor: " + type_id);
    }
    if (!resolved.value().preview_supported || !resolved.value().export_supported) {
        return base::Status::error(
            base::ErrorCode::kInvalidArgument,
            "clip factory descriptor must support preview and export: " + type_id);
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "clip factory is empty");
    }
    const auto key = std::make_pair(type_id, version);
    if (clip_factories_.contains(key)) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   "clip factory already registered: " + type_id);
    }
    clip_factories_.emplace(key, std::move(factory));
    return base::Status::success();
}

base::Result<std::unique_ptr<ClipCompiler>> NodeRegistry::create_clip_compiler(
    const std::string& type_id, std::optional<std::uint32_t> version) const {
    const auto descriptor = this->descriptor(type_id, version);
    if (!descriptor.ok()) {
        return descriptor.status();
    }
    if (descriptor.value().tier != NodeTier::Clip) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "node type is not a Clip node: " + type_id);
    }
    const auto iterator =
        clip_factories_.find({descriptor.value().type_id, descriptor.value().version});
    if (iterator == clip_factories_.end() || !iterator->second) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "clip compiler is not registered: " + type_id);
    }
    return iterator->second();
}

base::Status NodeRegistry::register_render_factory(const std::string& type_id,
                                                   std::uint32_t version,
                                                   RenderNodeFactory factory) {
    const auto resolved = this->descriptor(type_id, version);
    if (!resolved.ok()) {
        return resolved.status();
    }
    if (resolved.value().tier != NodeTier::Render) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "render factory requires a Render tier descriptor: " + type_id);
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "render factory is empty");
    }
    const auto key = std::make_pair(type_id, version);
    if (render_factories_.contains(key)) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   "render factory already registered: " + type_id);
    }
    render_factories_.emplace(key, std::move(factory));
    return base::Status::success();
}

base::Result<std::unique_ptr<RenderNode>> NodeRegistry::create_render(
    const std::string& type_id, std::optional<std::uint32_t> version,
    const RenderPrepareContext& context) const {
    const auto resolved = this->descriptor(type_id, version);
    if (!resolved.ok()) {
        return resolved.status();
    }
    if (resolved.value().tier != NodeTier::Render) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "node type is not a Render node: " + type_id);
    }
    const auto iterator =
        render_factories_.find({resolved.value().type_id, resolved.value().version});
    if (iterator == render_factories_.end() || !iterator->second) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "render node factory is not registered: " + type_id);
    }
    auto created = iterator->second(context);
    if (!created.ok()) {
        return created.status();
    }
    if (!created.value()) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "render factory returned null: " + type_id);
    }
    const base::Status prepared = created.value()->prepare(context);
    if (!prepared.ok()) {
        return prepared;
    }
    return created;
}

base::Status NodeRegistry::register_task_factory(const std::string& type_id, std::uint32_t version,
                                                 TaskNodeFactory factory) {
    if (type_id.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "task type id is empty");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "task factory is empty");
    }
    const auto key = std::make_pair(type_id, version);
    if (entries_.find(key) == entries_.end()) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "task descriptor is not registered: " + type_id);
    }
    if (entries_.at(key).descriptor.tier != NodeTier::Processing) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "node type is not a Processing task: " + type_id);
    }
    task_factories_[key] = std::move(factory);
    return base::Status::success();
}

base::Result<std::unique_ptr<TaskNode>> NodeRegistry::create_task(
    const std::string& type_id, std::optional<std::uint32_t> version) const {
    const auto resolved = descriptor(type_id, version);
    if (!resolved.ok()) {
        return resolved.status();
    }
    if (resolved.value().tier != NodeTier::Processing) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "node type is not a Processing task: " + type_id);
    }
    const auto iterator =
        task_factories_.find({resolved.value().type_id, resolved.value().version});
    if (iterator == task_factories_.end() || !iterator->second) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   "task factory is not registered: " + type_id);
    }
    TaskInitializeContext context;
    context.id = generate_uuid_v7();
    context.type_id = resolved.value().type_id;
    context.version = resolved.value().version;
    for (const ParamDescriptor& descriptor_entry : resolved.value().params) {
        if (!descriptor_entry.id.empty()) {
            context.params.constants[descriptor_entry.id] = descriptor_entry.default_value;
        }
    }
    auto created = iterator->second(context);
    if (!created.ok()) {
        return created.status();
    }
    if (!created.value()) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "task factory returned null: " + type_id);
    }
    return created;
}

void NodeRegistry::remove_plugin(const std::string& plugin_id) {
    for (auto iterator = entries_.begin(); iterator != entries_.end();) {
        if (iterator->second.plugin_id == plugin_id) {
            const auto factory = clip_factories_.find(iterator->first);
            if (factory != clip_factories_.end()) {
                clip_factories_.erase(factory);
            }
            const auto render_factory = render_factories_.find(iterator->first);
            if (render_factory != render_factories_.end()) {
                render_factories_.erase(render_factory);
            }
            const auto task_factory = task_factories_.find(iterator->first);
            if (task_factory != task_factories_.end()) {
                task_factories_.erase(task_factory);
            }
            iterator = entries_.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

}  // namespace rookie::nle
