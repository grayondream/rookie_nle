#pragma once

#include <cstdint>
#include <string>
#include <variant>

namespace rookie::nle {

enum class EffectType {
    Blur,
    Brightness,
    Contrast,
    Saturation,
    Invert,
    ColorConvert,
    Scale,
    ModelSegmentation,
    ModelGeneric,
    Custom,
    Sticker,
    Rotate,
    Grayscale,
    Starlight,
};

enum class InterpType {
    Linear,
    Step,
    Bezier,
};

using ParamValue = std::variant<std::int64_t, float, bool, std::string>;

enum class Boundary {
    In,
    Out,
};

enum class TransKind {
    CrossDissolve,
    Wipe,
    DipToBlack,
    Custom,
};

enum class SocketType {
    Media,
    Audio,
    Subtitle,
    Mask,
    Float,
    Int,
    Vector,
    Color,
    String,
    Bool,
    Field,
};

enum class FieldDomain {
    Frame,
    Pixel,
    Track,
    Clip,
    Event,
};

}  // namespace rookie::nle
