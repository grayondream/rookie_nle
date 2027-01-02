#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "core/effect_value.h"
#include "core/frame.h"
#include "core/signature.h"
#include "core/uuid.h"

namespace rookie::nle {

struct Keyframe {
    FrameNumber time{0};
    float value{0.0F};
    InterpType interp{InterpType::Linear};

    bool operator==(const Keyframe&) const noexcept = default;
};

struct KeyframeTrack {
    std::vector<Keyframe> keys{};

    [[nodiscard]] float evaluate(FrameNumber frame) const;
    void normalize();

    bool operator==(const KeyframeTrack&) const noexcept = default;
};

struct ParamSet {
    std::map<std::string, ParamValue> constants{};
    std::map<std::string, KeyframeTrack> tracks{};

    void set(std::string name, ParamValue value);
    void set_track(std::string name, KeyframeTrack track);
    void erase(const std::string& name);

    [[nodiscard]] bool contains(const std::string& name) const;
    [[nodiscard]] bool is_animated(const std::string& name) const;
    [[nodiscard]] float evaluate_number(const std::string& name, FrameNumber frame,
                                        float fallback = 0.0F) const;
    [[nodiscard]] ContentSignature signature() const;

    bool operator==(const ParamSet&) const noexcept = default;
};

struct NodeInstance {
    EffectId id{};
    std::string type_id{};
    std::uint32_t type_version{1};
    ParamSet params{};
    FrameRange active_range{0, 0};
    bool enabled{true};
    std::string node_group_id{};

    [[nodiscard]] bool active_at(FrameNumber timeline_frame, const FrameRange& clip_range) const {
        if (active_range.empty()) {
            return clip_range.contains(timeline_frame);
        }
        return active_range.contains(timeline_frame);
    }

    bool operator==(const NodeInstance&) const noexcept = default;
};

inline std::string legacy_effect_type_id(EffectType type) {
    const char* name = "custom";
    switch (type) {
        case EffectType::Blur:
            name = "blur";
            break;
        case EffectType::Brightness:
            name = "brightness";
            break;
        case EffectType::Contrast:
            name = "contrast";
            break;
        case EffectType::Saturation:
            name = "saturation";
            break;
        case EffectType::Invert:
            name = "invert";
            break;
        case EffectType::ColorConvert:
            name = "color_convert";
            break;
        case EffectType::Scale:
            name = "scale";
            break;
        case EffectType::ModelSegmentation:
            name = "model_segmentation";
            break;
        case EffectType::ModelGeneric:
            name = "model_generic";
            break;
        case EffectType::Custom:
            name = "custom";
            break;
        case EffectType::Sticker:
            name = "sticker";
            break;
        case EffectType::Rotate:
            name = "rotate";
            break;
        case EffectType::Grayscale:
            name = "grayscale";
            break;
        case EffectType::Starlight:
            name = "starlight";
            break;
    }
    return std::string("rookie.effect.") + name;
}

inline std::string legacy_transition_type_id(TransKind kind) {
    const char* name = "custom";
    switch (kind) {
        case TransKind::CrossDissolve:
            name = "cross_dissolve";
            break;
        case TransKind::Wipe:
            name = "wipe";
            break;
        case TransKind::DipToBlack:
            name = "dip_to_black";
            break;
        case TransKind::Custom:
            name = "custom";
            break;
    }
    return std::string("rookie.transition.") + name;
}

struct Effect : NodeInstance {
    // Legacy compatibility enum; type_id/type_version are authoritative.
    EffectType type{EffectType::Custom};

    [[nodiscard]] std::string effective_type_id() const {
        return type_id.empty() ? legacy_effect_type_id(type) : type_id;
    }

    bool operator==(const Effect& other) const noexcept {
        const auto as_instance = [](const Effect& effect) {
            NodeInstance instance = static_cast<const NodeInstance&>(effect);
            instance.type_id = effect.effective_type_id();
            return instance;
        };
        return as_instance(*this) == as_instance(other);
    }
};

struct Transition {
    TransitionId id{};
    Boundary boundary{Boundary::Out};
    TransKind kind{TransKind::CrossDissolve};
    std::string type_id{};
    std::uint32_t type_version{1};
    FrameNumber duration{0};
    ParamSet params{};

    [[nodiscard]] std::string effective_type_id() const {
        return type_id.empty() ? legacy_transition_type_id(kind) : type_id;
    }

    bool operator==(const Transition& other) const noexcept {
        return id == other.id && boundary == other.boundary &&
               effective_type_id() == other.effective_type_id() &&
               type_version == other.type_version && duration == other.duration &&
               params == other.params;
    }
};

}  // namespace rookie::nle
