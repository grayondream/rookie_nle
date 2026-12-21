#pragma once

#include <cstddef>
#include <optional>
#include <vector>

#include "core/frame.h"
#include "core/signature.h"
#include "timeline/timeline.h"

namespace rookie::nle {

struct FrameMapping {
    enum class Policy {
        Nearest,
        Repeat,
        Drop,
    };

    Rational src_rate{30, 1};
    Rational dst_rate{30, 1};
    Policy policy{Policy::Nearest};

    [[nodiscard]] bool valid() const noexcept {
        return src_rate.valid() && src_rate.num > 0 && dst_rate.valid() && dst_rate.num > 0;
    }

    [[nodiscard]] FrameNumber to_source(FrameNumber timeline_frame) const;
    [[nodiscard]] std::optional<FrameNumber> map(FrameNumber timeline_frame) const;
};

struct FrameMapStep {
    enum class Kind {
        Rate,
        Clip,
    };

    Kind kind{Kind::Rate};
    FrameMapping::Policy policy{FrameMapping::Policy::Nearest};
    Rational src_rate{30, 1};
    Rational dst_rate{30, 1};
    Rational source_rate{30, 1};
    Rational project_rate{30, 1};
    Rational speed{1, 1};
    FrameNumber timeline_start{0};
    FrameNumber source_start{0};

    bool operator==(const FrameMapStep&) const noexcept = default;
};

class FrameMapper {
public:
    FrameMapper() = default;

    void append_rate(const Rational& project_rate, const Rational& output_rate,
                     FrameMapping::Policy policy);
    void append_clip(const Clip& clip, const Rational& project_frame_rate,
                     FrameMapping::Policy policy);

    [[nodiscard]] FrameNumber map(FrameNumber output_frame) const;
    [[nodiscard]] bool identity() const noexcept {
        return steps_.empty();
    }
    [[nodiscard]] const std::vector<FrameMapStep>& steps() const noexcept {
        return steps_;
    }
    [[nodiscard]] ContentSignature signature() const;

private:
    std::vector<FrameMapStep> steps_{};
};

[[nodiscard]] FrameNumber map_clip_frame(
    const Clip& clip, const Rational& project_frame_rate, FrameNumber timeline_frame,
    FrameMapping::Policy policy = FrameMapping::Policy::Nearest);

}  // namespace rookie::nle
