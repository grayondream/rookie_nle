#include "timeline/frame_mapping.h"

#include <limits>

namespace rookie::nle {
namespace {

using Wide = __int128_t;

Wide floor_div(Wide numerator, Wide denominator) {
    Wide quotient = numerator / denominator;
    const Wide remainder = numerator % denominator;
    if (remainder != 0 && ((remainder < 0) != (denominator < 0))) {
        --quotient;
    }
    return quotient;
}

Wide ceil_div(Wide numerator, Wide denominator) {
    return -floor_div(-numerator, denominator);
}

FrameNumber map_rational(Wide offset, Wide numerator, Wide denominator,
                         FrameMapping::Policy policy) {
    Wide mapped = 0;
    switch (policy) {
        case FrameMapping::Policy::Repeat:
            mapped = floor_div(offset * numerator, denominator);
            break;
        case FrameMapping::Policy::Nearest:
            mapped = floor_div(2 * offset * numerator + denominator, 2 * denominator);
            break;
        case FrameMapping::Policy::Drop:
            mapped = ceil_div(offset * numerator, denominator);
            break;
    }
    if (mapped < 0) {
        mapped = 0;
    }
    if (mapped > std::numeric_limits<FrameNumber>::max()) {
        return std::numeric_limits<FrameNumber>::max();
    }
    return static_cast<FrameNumber>(mapped);
}

FrameNumber map_clip_fields(const Clip& clip, const Rational& project_frame_rate,
                            FrameNumber timeline_frame, FrameMapping::Policy policy) {
    if (!clip.source_frame_rate.valid() || !project_frame_rate.valid() ||
        !clip.speed.valid() || clip.source_frame_rate.num == 0 ||
        project_frame_rate.num == 0 || clip.speed.num == 0) {
        return clip.source_range.start;
    }
    const Wide offset = static_cast<Wide>(timeline_frame) -
                        static_cast<Wide>(clip.timeline_range.start);
    const Wide numerator = static_cast<Wide>(clip.source_frame_rate.num) *
                           static_cast<Wide>(clip.speed.num) *
                           static_cast<Wide>(project_frame_rate.den);
    const Wide denominator = static_cast<Wide>(clip.source_frame_rate.den) *
                             static_cast<Wide>(clip.speed.den) *
                             static_cast<Wide>(project_frame_rate.num);
    const FrameNumber mapped = map_rational(offset, numerator, denominator, policy);
    const Wide absolute = static_cast<Wide>(clip.source_range.start) + mapped;
    if (absolute > std::numeric_limits<FrameNumber>::max()) {
        return std::numeric_limits<FrameNumber>::max();
    }
    return static_cast<FrameNumber>(absolute);
}

void hash_rational(ContentHasher& hasher, const Rational& rational) {
    hasher.add_i64(rational.num);
    hasher.add_i64(rational.den);
}

}  // namespace

FrameNumber FrameMapping::to_source(FrameNumber timeline_frame) const {
    if (!valid() || timeline_frame <= 0) {
        return 0;
    }
    const Wide numerator =
        static_cast<Wide>(src_rate.num) * static_cast<Wide>(dst_rate.den);
    const Wide denominator =
        static_cast<Wide>(src_rate.den) * static_cast<Wide>(dst_rate.num);
    return map_rational(static_cast<Wide>(timeline_frame), numerator, denominator, policy);
}

std::optional<FrameNumber> FrameMapping::map(FrameNumber timeline_frame) const {
    if (!valid() || timeline_frame < 0) {
        return std::nullopt;
    }
    return to_source(timeline_frame);
}

FrameNumber map_clip_frame(const Clip& clip, const Rational& project_frame_rate,
                           FrameNumber timeline_frame, FrameMapping::Policy policy) {
    return map_clip_fields(clip, project_frame_rate, timeline_frame, policy);
}

void FrameMapper::append_rate(const Rational& project_rate, const Rational& output_rate,
                              FrameMapping::Policy policy) {
    FrameMapStep step;
    step.kind = FrameMapStep::Kind::Rate;
    step.policy = policy;
    step.src_rate = project_rate;
    step.dst_rate = output_rate;
    steps_.push_back(step);
}

void FrameMapper::append_clip(const Clip& clip, const Rational& project_frame_rate,
                              FrameMapping::Policy policy) {
    FrameMapStep step;
    step.kind = FrameMapStep::Kind::Clip;
    step.policy = policy;
    step.source_rate = clip.source_frame_rate;
    step.project_rate = project_frame_rate;
    step.speed = clip.speed;
    step.timeline_start = clip.timeline_range.start;
    step.source_start = clip.source_range.start;
    steps_.push_back(step);
}

FrameNumber FrameMapper::map(FrameNumber output_frame) const {
    FrameNumber frame = output_frame;
    for (const FrameMapStep& step : steps_) {
        if (step.kind == FrameMapStep::Kind::Rate) {
            frame = FrameMapping{step.src_rate, step.dst_rate, step.policy}.to_source(frame);
            continue;
        }
        if (!step.source_rate.valid() || !step.project_rate.valid() ||
            !step.speed.valid() || step.source_rate.num == 0 ||
            step.project_rate.num == 0 || step.speed.num == 0) {
            frame = step.source_start;
            continue;
        }
        const Wide offset = static_cast<Wide>(frame) -
                            static_cast<Wide>(step.timeline_start);
        const Wide numerator = static_cast<Wide>(step.source_rate.num) *
                               static_cast<Wide>(step.speed.num) *
                               static_cast<Wide>(step.project_rate.den);
        const Wide denominator = static_cast<Wide>(step.source_rate.den) *
                                 static_cast<Wide>(step.speed.den) *
                                 static_cast<Wide>(step.project_rate.num);
        const FrameNumber mapped = map_rational(offset, numerator, denominator, step.policy);
        const Wide absolute = static_cast<Wide>(step.source_start) + mapped;
        frame = absolute > std::numeric_limits<FrameNumber>::max()
                    ? std::numeric_limits<FrameNumber>::max()
                    : static_cast<FrameNumber>(absolute);
    }
    return frame;
}

ContentSignature FrameMapper::signature() const {
    ContentHasher hasher;
    hasher.add_u64(steps_.size());
    for (const FrameMapStep& step : steps_) {
        hasher.add_u64(static_cast<std::uint64_t>(step.kind));
        hasher.add_u64(static_cast<std::uint64_t>(step.policy));
        hash_rational(hasher, step.src_rate);
        hash_rational(hasher, step.dst_rate);
        hash_rational(hasher, step.source_rate);
        hash_rational(hasher, step.project_rate);
        hash_rational(hasher, step.speed);
        hasher.add_i64(step.timeline_start);
        hasher.add_i64(step.source_start);
    }
    return hasher.finish();
}

}  // namespace rookie::nle
