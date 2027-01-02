#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "algorithm/algorithm_registry.h"
#include "plugin/node_descriptor.h"

namespace rookie::nle {

inline std::string effect_modifier_type_id(const EffectDescriptor& effect) {
    return effect.type_id.empty() ? effect_type_id(effect.type) : effect.type_id;
}

inline std::string transition_modifier_type_id(const TransitionDescriptor& transition) {
    return transition.type_id.empty() ? transition_type_id(transition.kind) : transition.type_id;
}

inline NodeDescriptor make_effect_descriptor(const EffectDescriptor& effect, std::string type_id,
                                             std::vector<std::string> tags = {}) {
    NodeDescriptor descriptor;
    descriptor.type_id = std::move(type_id);
    descriptor.version = effect.type_version;
    descriptor.tier = NodeTier::Render;
    descriptor.display_name = effect.name;
    descriptor.category = "Effect";
    descriptor.tags = std::move(tags);
    descriptor.inputs = {NodeSocketDescriptor{"In", SocketType::Media, false}};
    descriptor.outputs = {NodeSocketDescriptor{"Out", SocketType::Media, false}};
    descriptor.params = effect.params;
    descriptor.resource_mask = static_cast<std::uint64_t>(NodeResource::Gpu);
    return descriptor;
}

inline NodeDescriptor make_transition_descriptor(const TransitionDescriptor& transition,
                                                 std::string type_id,
                                                 std::vector<std::string> tags = {}) {
    NodeDescriptor descriptor;
    descriptor.type_id = std::move(type_id);
    descriptor.version = transition.type_version;
    descriptor.tier = NodeTier::Render;
    descriptor.display_name = transition.name;
    descriptor.category = "Transition";
    descriptor.tags = std::move(tags);
    descriptor.inputs = {NodeSocketDescriptor{"Previous", SocketType::Media, false},
                         NodeSocketDescriptor{"Next", SocketType::Media, false}};
    descriptor.outputs = {NodeSocketDescriptor{"Out", SocketType::Media, false}};
    descriptor.params = transition.params;
    descriptor.resource_mask = static_cast<std::uint64_t>(NodeResource::Gpu);
    return descriptor;
}

}  // namespace rookie::nle
