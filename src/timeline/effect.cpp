#include "timeline/effect.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

namespace rookie::nle {
namespace {

void hash_param_value(ContentHasher& hasher, const ParamValue& value) {
    hasher.add_u64(static_cast<std::uint64_t>(value.index()));
    std::visit(
        [&hasher](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, std::int64_t>) {
                hasher.add_i64(item);
            } else if constexpr (std::is_same_v<T, float>) {
                hasher.add_float(item);
            } else if constexpr (std::is_same_v<T, bool>) {
                hasher.add_bool(item);
            } else {
                hasher.add_string(item);
            }
        },
        value);
}

void hash_keyframe_track(ContentHasher& hasher, const KeyframeTrack& track) {
    hasher.add_u64(track.keys.size());
    for (const Keyframe& key : track.keys) {
        hasher.add_i64(key.time);
        hasher.add_float(key.value);
        hasher.add_u64(static_cast<std::uint64_t>(key.interp));
    }
}

float hermite(float p0, float p1, float m0, float m1, float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return (2.0F * t3 - 3.0F * t2 + 1.0F) * p0 + (t3 - 2.0F * t2 + t) * m0 +
           (-2.0F * t3 + 3.0F * t2) * p1 + (t3 - t2) * m1;
}

}  // namespace

void KeyframeTrack::normalize() {
    std::stable_sort(keys.begin(), keys.end(),
                     [](const Keyframe& lhs, const Keyframe& rhs) { return lhs.time < rhs.time; });
}

float KeyframeTrack::evaluate(FrameNumber frame) const {
    if (keys.empty()) {
        return 0.0F;
    }
    if (frame <= keys.front().time) {
        return keys.front().value;
    }
    if (frame >= keys.back().time) {
        return keys.back().value;
    }

    for (std::size_t index = 0; index + 1 < keys.size(); ++index) {
        const Keyframe& left = keys[index];
        const Keyframe& right = keys[index + 1];
        if (frame < left.time || frame >= right.time) {
            continue;
        }
        if (right.time == left.time) {
            return right.value;
        }
        const float span = static_cast<float>(right.time - left.time);
        const float t = static_cast<float>(frame - left.time) / span;
        switch (left.interp) {
            case InterpType::Step:
                return left.value;
            case InterpType::Linear:
                return left.value + (right.value - left.value) * t;
            case InterpType::Bezier: {
                float m0 = 0.0F;
                float m1 = 0.0F;
                if (index > 0) {
                    const Keyframe& previous = keys[index - 1];
                    const float previous_span = static_cast<float>(left.time - previous.time);
                    m0 = (right.value - previous.value) / (previous_span + span) * span;
                }
                if (index + 2 < keys.size()) {
                    const Keyframe& next = keys[index + 2];
                    const float next_span = static_cast<float>(next.time - right.time);
                    m1 = (next.value - left.value) / (span + next_span) * span;
                }
                return hermite(left.value, right.value, m0, m1, t);
            }
        }
    }
    return keys.back().value;
}

void ParamSet::set(std::string name, ParamValue value) {
    tracks.erase(name);
    constants[std::move(name)] = std::move(value);
}

void ParamSet::set_track(std::string name, KeyframeTrack track) {
    track.normalize();
    constants.erase(name);
    tracks[std::move(name)] = std::move(track);
}

void ParamSet::erase(const std::string& name) {
    constants.erase(name);
    tracks.erase(name);
}

bool ParamSet::contains(const std::string& name) const {
    return constants.contains(name) || tracks.contains(name);
}

bool ParamSet::is_animated(const std::string& name) const {
    return tracks.contains(name);
}

float ParamSet::evaluate_number(const std::string& name, FrameNumber frame,
                                float fallback) const {
    if (const auto track = tracks.find(name); track != tracks.end()) {
        return track->second.evaluate(frame);
    }
    const auto constant = constants.find(name);
    if (constant == constants.end()) {
        return fallback;
    }
    return std::visit(
        [fallback](const auto& value) -> float {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, std::int64_t>) {
                return static_cast<float>(value);
            } else if constexpr (std::is_same_v<T, float>) {
                return value;
            } else if constexpr (std::is_same_v<T, bool>) {
                return value ? 1.0F : 0.0F;
            } else {
                return fallback;
            }
        },
        constant->second);
}

ContentSignature ParamSet::signature() const {
    ContentHasher hasher;
    hasher.add_u64(constants.size());
    for (const auto& [name, value] : constants) {
        hasher.add_string(name);
        hash_param_value(hasher, value);
    }
    hasher.add_u64(tracks.size());
    for (const auto& [name, track] : tracks) {
        hasher.add_string(name);
        hash_keyframe_track(hasher, track);
    }
    return hasher.finish();
}

}  // namespace rookie::nle
