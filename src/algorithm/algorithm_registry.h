#pragma once

#include <optional>
#include <string>
#include <vector>

#include "error/result.h"
#include "nle/types.h"
#include "timeline/effect.h"

namespace rookie::nle {

[[nodiscard]] std::vector<EffectDescriptor> effect_catalog();
[[nodiscard]] std::vector<TransitionDescriptor> transition_catalog();

[[nodiscard]] std::string effect_type_id(EffectType type);
[[nodiscard]] std::string transition_type_id(TransKind kind);
[[nodiscard]] std::optional<EffectType> effect_type_from_id(const std::string& type_id);
[[nodiscard]] std::optional<TransKind> transition_kind_from_id(const std::string& type_id);
[[nodiscard]] base::Result<EffectDescriptor> effect_descriptor(EffectType type);
[[nodiscard]] base::Result<TransitionDescriptor> transition_descriptor(TransKind kind);

[[nodiscard]] base::Result<Effect> make_default_effect(EffectType type, EffectId id,
                                                       FrameRange active_range = {});
[[nodiscard]] base::Result<Transition> make_default_transition(TransKind kind, TransitionId id,
                                                               Boundary boundary,
                                                               FrameNumber duration);

}  // namespace rookie::nle
