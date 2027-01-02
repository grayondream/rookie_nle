#include "algorithm/algorithm_registry.h"

#include <cstdint>
#include <string>
#include <utility>

#include "algorithm/compositor.h"
#include "algorithm/image_effect.h"
#include "algorithm/sticker_renderer.h"

namespace rookie::nle {

std::string effect_type_id(EffectType type) {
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

std::string transition_type_id(TransKind kind) {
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

namespace {

ParamDescriptor float_param(std::string id, std::string label, float default_value, double min,
                            double max, double step, bool animatable) {
    ParamDescriptor descriptor;
    descriptor.id = std::move(id);
    descriptor.label = std::move(label);
    descriptor.type = ParamValueType::Float;
    descriptor.default_value = default_value;
    descriptor.min = min;
    descriptor.max = max;
    descriptor.step = step;
    descriptor.animatable = animatable;
    return descriptor;
}

ParamDescriptor string_param(std::string id, std::string label, std::string default_value) {
    ParamDescriptor descriptor;
    descriptor.id = std::move(id);
    descriptor.label = std::move(label);
    descriptor.type = ParamValueType::String;
    descriptor.default_value = std::move(default_value);
    descriptor.animatable = false;
    return descriptor;
}

ParamDescriptor int_param(std::string id, std::string label, std::int64_t default_value) {
    ParamDescriptor descriptor;
    descriptor.id = std::move(id);
    descriptor.label = std::move(label);
    descriptor.type = ParamValueType::Int;
    descriptor.default_value = default_value;
    descriptor.animatable = false;
    return descriptor;
}

std::vector<EffectDescriptor>& mutable_effect_catalog() {
    static std::vector<EffectDescriptor> catalog = []() {
        std::vector<EffectDescriptor> result;

        EffectDescriptor brightness;
        brightness.type = EffectType::Brightness;
        brightness.name = "Brightness";
        brightness.tags = {"color"};
        brightness.params.push_back(
            float_param("brightness", "Brightness", 0.0F, -1.0, 1.0, 0.01, true));
        result.push_back(std::move(brightness));

        EffectDescriptor contrast;
        contrast.type = EffectType::Contrast;
        contrast.name = "Contrast";
        contrast.tags = {"color"};
        contrast.params.push_back(float_param("contrast", "Contrast", 1.0F, 0.0, 4.0, 0.01, true));
        result.push_back(std::move(contrast));

        EffectDescriptor saturation;
        saturation.type = EffectType::Saturation;
        saturation.name = "Saturation";
        saturation.tags = {"color"};
        saturation.params.push_back(
            float_param("saturation", "Saturation", 1.0F, 0.0, 4.0, 0.01, true));
        result.push_back(std::move(saturation));

        EffectDescriptor invert;
        invert.type = EffectType::Invert;
        invert.name = "Invert";
        invert.tags = {"color"};
        invert.params.push_back(float_param("amount", "Amount", 1.0F, 0.0, 1.0, 0.01, true));
        result.push_back(std::move(invert));

        EffectDescriptor blur;
        blur.type = EffectType::Blur;
        blur.name = "Blur";
        blur.tags = {"filter"};
        result.push_back(std::move(blur));

        EffectDescriptor scale;
        scale.type = EffectType::Scale;
        scale.name = "Scale";
        scale.tags = {"transform"};
        scale.params.push_back(float_param("scale_x", "Scale X", 1.0F, 0.01, 16.0, 0.01, true));
        scale.params.push_back(float_param("scale_y", "Scale Y", 1.0F, 0.01, 16.0, 0.01, true));
        scale.params.push_back(float_param("center_x", "Center X", 0.5F, 0.0, 1.0, 0.01, true));
        scale.params.push_back(float_param("center_y", "Center Y", 0.5F, 0.0, 1.0, 0.01, true));
        result.push_back(std::move(scale));

        EffectDescriptor rotate;
        rotate.type = EffectType::Rotate;
        rotate.name = "Rotate";
        rotate.tags = {"transform"};
        rotate.params.push_back(float_param("angle", "Angle", 0.0F, -360.0, 360.0, 1.0, true));
        rotate.params.push_back(float_param("center_x", "Center X", 0.5F, 0.0, 1.0, 0.01, true));
        rotate.params.push_back(float_param("center_y", "Center Y", 0.5F, 0.0, 1.0, 0.01, true));
        result.push_back(std::move(rotate));

        EffectDescriptor grayscale;
        grayscale.type = EffectType::Grayscale;
        grayscale.name = "Grayscale";
        grayscale.tags = {"color"};
        grayscale.params.push_back(float_param("amount", "Amount", 1.0F, 0.0, 1.0, 0.01, true));
        result.push_back(std::move(grayscale));

        EffectDescriptor starlight;
        starlight.type = EffectType::Starlight;
        starlight.name = "Starlight";
        starlight.tags = {"overlay"};
        starlight.params.push_back(float_param("density", "Density", 0.12F, 0.0, 1.0, 0.01, true));
        starlight.params.push_back(float_param("size", "Size", 0.06F, 0.01, 0.5, 0.01, true));
        starlight.params.push_back(
            float_param("intensity", "Intensity", 1.2F, 0.0, 4.0, 0.01, true));
        starlight.params.push_back(
            float_param("twinkle_speed", "Twinkle Speed", 1.5F, 0.0, 10.0, 0.01, true));
        starlight.params.push_back(string_param("color", "Color", "#fff4c2"));
        starlight.params.push_back(int_param("seed", "Seed", std::int64_t{0}));
        result.push_back(std::move(starlight));

        EffectDescriptor segmentation;
        segmentation.type = EffectType::ModelSegmentation;
        segmentation.name = "Model Segmentation";
        segmentation.tags = {"inference"};
        segmentation.available = false;
        segmentation.unavailable_reason = "inference effect backend is not available";
        result.push_back(std::move(segmentation));

        EffectDescriptor generic_model;
        generic_model.type = EffectType::ModelGeneric;
        generic_model.name = "Model Generic";
        generic_model.tags = {"inference"};
        generic_model.available = false;
        generic_model.unavailable_reason = "inference effect backend is not available";
        result.push_back(std::move(generic_model));

        EffectDescriptor custom;
        custom.type = EffectType::Custom;
        custom.name = "Custom";
        custom.available = false;
        custom.unavailable_reason = "custom effect has no registered backend";
        result.push_back(std::move(custom));

        EffectDescriptor sticker;
        sticker.type = EffectType::Sticker;
        sticker.name = "Sticker";
        sticker.tags = {"overlay", "compose"};
        sticker.params.push_back(float_param("x", "Center X", 0.5F, 0.0, 1.0, 0.01, true));
        sticker.params.push_back(float_param("y", "Center Y", 0.5F, 0.0, 1.0, 0.01, true));
        sticker.params.push_back(float_param("scale", "Scale", 0.3F, 0.01, 1.0, 0.01, true));
        sticker.params.push_back(float_param("opacity", "Opacity", 1.0F, 0.0, 1.0, 0.01, true));
        sticker.params.push_back(string_param("color", "Color", "#ffffff"));
        result.push_back(std::move(sticker));
        return result;
    }();
    return catalog;
}

std::vector<TransitionDescriptor>& mutable_transition_catalog() {
    static std::vector<TransitionDescriptor> catalog = []() {
        std::vector<TransitionDescriptor> result;
        TransitionDescriptor dissolve;
        dissolve.kind = TransKind::CrossDissolve;
        dissolve.name = "Cross Dissolve";
        dissolve.tags = {"blend"};
        result.push_back(std::move(dissolve));

        TransitionDescriptor wipe;
        wipe.kind = TransKind::Wipe;
        wipe.name = "Wipe";
        wipe.tags = {"blend"};
        result.push_back(std::move(wipe));

        TransitionDescriptor dip;
        dip.kind = TransKind::DipToBlack;
        dip.name = "Dip To Black";
        dip.tags = {"blend"};
        result.push_back(std::move(dip));

        TransitionDescriptor custom;
        custom.kind = TransKind::Custom;
        custom.name = "Custom";
        custom.available = false;
        custom.unavailable_reason = "custom transition has no registered backend";
        result.push_back(std::move(custom));
        return result;
    }();
    return catalog;
}

}  // namespace

std::vector<EffectDescriptor> effect_catalog() {
    std::vector<EffectDescriptor> catalog = mutable_effect_catalog();
    for (EffectDescriptor& descriptor : catalog) {
        descriptor.type_id = effect_type_id(descriptor.type);
        descriptor.type_version = 1;
        if (descriptor.type == EffectType::Sticker) {
            descriptor.available = has_sticker_renderer_backend();
            descriptor.unavailable_reason =
                descriptor.available ? std::string{} : "sticker renderer backend is not available";
        } else if (descriptor.type == EffectType::ModelSegmentation ||
                   descriptor.type == EffectType::ModelGeneric) {
            descriptor.available = false;
            descriptor.unavailable_reason = "inference effect backend is not available";
        } else if (descriptor.type == EffectType::Custom) {
            descriptor.available = has_image_effect_backend(EffectType::Custom);
            descriptor.unavailable_reason =
                descriptor.available ? std::string{} : "custom effect has no registered backend";
        } else {
            descriptor.available = has_image_effect_backend(descriptor.type);
            descriptor.unavailable_reason =
                descriptor.available ? std::string{} : "image effect backend is not available";
        }
    }
    return catalog;
}

std::vector<TransitionDescriptor> transition_catalog() {
    std::vector<TransitionDescriptor> catalog = mutable_transition_catalog();
    const bool renderer_available = has_transition_renderer_backend();
    for (TransitionDescriptor& descriptor : catalog) {
        descriptor.type_id = transition_type_id(descriptor.kind);
        descriptor.type_version = 1;
        if (descriptor.kind == TransKind::Custom) {
            descriptor.available = false;
            descriptor.unavailable_reason = "custom transition has no registered backend";
        } else {
            descriptor.available = renderer_available;
            descriptor.unavailable_reason = descriptor.available
                                                ? std::string{}
                                                : "transition renderer backend is not available";
        }
    }
    return catalog;
}

base::Result<EffectDescriptor> effect_descriptor(EffectType type) {
    for (const EffectDescriptor& descriptor : effect_catalog()) {
        if (descriptor.type == type) {
            return descriptor;
        }
    }
    return base::Status::error(base::ErrorCode::kNotFound, "effect type is not registered");
}

base::Result<TransitionDescriptor> transition_descriptor(TransKind kind) {
    for (const TransitionDescriptor& descriptor : transition_catalog()) {
        if (descriptor.kind == kind) {
            return descriptor;
        }
    }
    return base::Status::error(base::ErrorCode::kNotFound, "transition kind is not registered");
}

base::Result<Effect> make_default_effect(EffectType type, EffectId id, FrameRange active_range) {
    auto descriptor = effect_descriptor(type);
    if (!descriptor.ok()) {
        return descriptor.status();
    }
    if (!descriptor.value().available) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   descriptor.value().unavailable_reason);
    }
    Effect effect;
    effect.id = id;
    effect.type = type;
    effect.type_id = descriptor.value().type_id;
    effect.type_version = descriptor.value().type_version;
    effect.active_range = active_range;
    for (const ParamDescriptor& param : descriptor.value().params) {
        effect.params.set(param.id, param.default_value);
    }
    return effect;
}

base::Result<Transition> make_default_transition(TransKind kind, TransitionId id, Boundary boundary,
                                                 FrameNumber duration) {
    auto descriptor = transition_descriptor(kind);
    if (!descriptor.ok()) {
        return descriptor.status();
    }
    if (!descriptor.value().available) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   descriptor.value().unavailable_reason);
    }
    Transition transition;
    transition.id = id;
    transition.boundary = boundary;
    transition.kind = kind;
    transition.type_id = descriptor.value().type_id;
    transition.type_version = descriptor.value().type_version;
    transition.duration = duration;
    for (const ParamDescriptor& param : descriptor.value().params) {
        transition.params.set(param.id, param.default_value);
    }
    return transition;
}

std::optional<EffectType> effect_type_from_id(const std::string& type_id) {
    constexpr EffectType kAll[] = {
        EffectType::Blur,         EffectType::Brightness,
        EffectType::Contrast,     EffectType::Saturation,
        EffectType::Invert,       EffectType::ColorConvert,
        EffectType::Scale,        EffectType::ModelSegmentation,
        EffectType::ModelGeneric, EffectType::Custom,
        EffectType::Sticker,      EffectType::Rotate,
        EffectType::Grayscale,    EffectType::Starlight,
    };
    for (EffectType type : kAll) {
        if (effect_type_id(type) == type_id) {
            return type;
        }
    }
    return std::nullopt;
}

std::optional<TransKind> transition_kind_from_id(const std::string& type_id) {
    constexpr TransKind kAll[] = {
        TransKind::CrossDissolve,
        TransKind::Wipe,
        TransKind::DipToBlack,
        TransKind::Custom,
    };
    for (TransKind kind : kAll) {
        if (transition_type_id(kind) == type_id) {
            return kind;
        }
    }
    return std::nullopt;
}

}  // namespace rookie::nle
