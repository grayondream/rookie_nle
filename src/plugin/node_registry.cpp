#include "plugin/node_registry.h"

#include <algorithm>
#include <set>
#include <string_view>
#include <utility>

namespace rookie::nle {
namespace {

using TypeKey = std::pair<std::string, std::uint32_t>;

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

base::Status accept_descriptor(const NodeDescriptor&) {
    return base::Status::success();
}

template <typename Factory, typename Validator>
base::Status register_tier_factory(std::map<TypeKey, Factory>& factories,
                                   const NodeRegistry& registry, const std::string& type_id,
                                   std::uint32_t version, NodeTier tier, std::string_view kind,
                                   Factory factory, Validator validate) {
    if (type_id.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   std::string(kind) + " type id is empty");
    }
    if (version == 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   std::string(kind) + " type version must be positive");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   std::string(kind) + " factory is empty");
    }
    const auto resolved = registry.descriptor(type_id, version);
    if (!resolved.ok()) {
        return resolved.status();
    }
    if (resolved.value().tier != tier) {
        return base::Status::error(
            base::ErrorCode::kInvalidArgument,
            std::string("node type is not a ") + std::string(kind) + ": " + type_id);
    }
    const base::Status valid = validate(resolved.value());
    if (!valid.ok()) {
        return valid;
    }
    const TypeKey key{type_id, version};
    if (factories.contains(key)) {
        return base::Status::error(base::ErrorCode::kAlreadyExists,
                                   std::string(kind) + " factory already registered: " + type_id);
    }
    factories.emplace(key, std::move(factory));
    return base::Status::success();
}

template <typename Factory>
base::Result<Factory> find_tier_factory(const std::map<TypeKey, Factory>& factories,
                                        const NodeRegistry& registry, const std::string& type_id,
                                        std::optional<std::uint32_t> version, NodeTier tier,
                                        std::string_view kind,
                                        NodeDescriptor* resolved_out = nullptr) {
    const auto resolved = registry.descriptor(type_id, version);
    if (!resolved.ok()) {
        return resolved.status();
    }
    if (resolved.value().tier != tier) {
        return base::Status::error(
            base::ErrorCode::kInvalidArgument,
            std::string("node type is not a ") + std::string(kind) + ": " + type_id);
    }
    const auto iterator = factories.find({resolved.value().type_id, resolved.value().version});
    if (iterator == factories.end() || !iterator->second) {
        return base::Status::error(base::ErrorCode::kNotFound,
                                   std::string(kind) + " factory is not registered: " + type_id);
    }
    if (resolved_out != nullptr) {
        *resolved_out = resolved.value();
    }
    return iterator->second;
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
    return register_tier_factory(
        clip_factories_, *this, type_id, version, NodeTier::Clip, "clip", std::move(factory),
        [&type_id](const NodeDescriptor& descriptor) {
            if (!descriptor.preview_supported || !descriptor.export_supported) {
                return base::Status::error(
                    base::ErrorCode::kInvalidArgument,
                    "clip factory descriptor must support preview and export: " + type_id);
            }
            return base::Status::success();
        });
}

base::Result<std::unique_ptr<ClipCompiler>> NodeRegistry::create_clip_compiler(
    const std::string& type_id, std::optional<std::uint32_t> version) const {
    auto factory =
        find_tier_factory(clip_factories_, *this, type_id, version, NodeTier::Clip, "clip");
    if (!factory.ok()) {
        return factory.status();
    }
    return factory.value()();
}

base::Status NodeRegistry::register_render_factory(const std::string& type_id,
                                                   std::uint32_t version,
                                                   RenderNodeFactory factory) {
    return register_tier_factory(render_factories_, *this, type_id, version, NodeTier::Render,
                                 "render", std::move(factory), accept_descriptor);
}

base::Result<std::unique_ptr<RenderNode>> NodeRegistry::create_render(
    const std::string& type_id, std::optional<std::uint32_t> version,
    const RenderPrepareContext& context) const {
    auto factory =
        find_tier_factory(render_factories_, *this, type_id, version, NodeTier::Render, "render");
    if (!factory.ok()) {
        return factory.status();
    }
    auto created = factory.value()(context);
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
    return register_tier_factory(task_factories_, *this, type_id, version, NodeTier::Processing,
                                 "task", std::move(factory), accept_descriptor);
}

base::Result<std::unique_ptr<TaskNode>> NodeRegistry::create_task(
    const std::string& type_id, std::optional<std::uint32_t> version) const {
    NodeDescriptor resolved_descriptor;
    auto factory = find_tier_factory(task_factories_, *this, type_id, version, NodeTier::Processing,
                                     "task", &resolved_descriptor);
    if (!factory.ok()) {
        return factory.status();
    }
    TaskInitializeContext context;
    context.id = generate_uuid_v7();
    context.type_id = resolved_descriptor.type_id;
    context.version = resolved_descriptor.version;
    for (const ParamDescriptor& param : resolved_descriptor.params) {
        if (!param.id.empty()) {
            context.params.constants[param.id] = param.default_value;
        }
    }
    auto created = factory.value()(context);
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
            clip_factories_.erase(iterator->first);
            render_factories_.erase(iterator->first);
            task_factories_.erase(iterator->first);
            iterator = entries_.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

}  // namespace rookie::nle
