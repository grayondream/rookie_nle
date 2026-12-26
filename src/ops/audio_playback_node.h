#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>

#include "nle/types.h"
#include "ops/operation.h"
#include "schedule/playback_clock.h"
#include "timeline/timeline.h"

namespace rookie::nle {

// Streams and mixes timeline audio into the sink. Samples of silence are emitted for gaps so the
// attached AudioPlaybackClock advances across the whole playback range.
class AudioPlaybackNode final : public OperationNode {
public:
    AudioPlaybackNode(NodeId id, Timeline timeline, std::filesystem::path media_root,
                      FrameRange range, Rational frame_rate, int sample_rate,
                      std::shared_ptr<AudioSink> sink,
                      std::shared_ptr<AudioPlaybackClock> clock,
                      std::shared_ptr<std::atomic<std::uint64_t>> active_generation,
                      std::uint64_t generation);
    ~AudioPlaybackNode() override;

    std::string_view type_name() const noexcept override {
        return "audio_playback";
    }
    [[nodiscard]] static OperationNodeDescriptor describe();
    OperationNodeDescriptor descriptor() const override;
    base::Status execute(OperationContext& context) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rookie::nle
