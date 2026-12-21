#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <variant>
#include <vector>

#include "core/frame.h"
#include "core/signature.h"
#include "core/uuid.h"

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
};

enum class InterpType {
    Linear,
    Step,
    Bezier,
};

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

using ParamValue = std::variant<std::int64_t, float, bool, std::string>;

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

struct Effect {
    EffectId id{};
    EffectType type{EffectType::Custom};
    ParamSet params{};
    FrameRange active_range{0, 0};

    [[nodiscard]] bool active_at(FrameNumber timeline_frame, const FrameRange& clip_range) const {
        if (active_range.empty()) {
            return clip_range.contains(timeline_frame);
        }
        return active_range.contains(timeline_frame);
    }

    bool operator==(const Effect&) const noexcept = default;
};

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

struct Transition {
    TransitionId id{};
    Boundary boundary{Boundary::Out};
    TransKind kind{TransKind::CrossDissolve};
    FrameNumber duration{0};
    ParamSet params{};

    bool operator==(const Transition&) const noexcept = default;
};

}  // namespace rookie::nle
