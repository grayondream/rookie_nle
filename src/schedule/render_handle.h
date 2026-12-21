#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>

#include "graph/plan.h"
#include "schedule/render_request.h"

namespace rookie::nle {

struct RenderJobState {
    mutable std::mutex mutex{};
    std::condition_variable cv{};
    RenderRequest request{};
    PlaybackContext playback{};
    std::shared_ptr<const ExecutionPlan> plan{};
    FrameRange range{0, 0};
    FrameNumber next_frame{0};
    FrameNumber last_rendered{-1};
    ProgressState state{ProgressState::Queued};
    bool paused{false};
    std::atomic<bool> cancel_requested{false};
    bool done{false};
    RenderReport report{};
    int priority{0};
    std::uint64_t sequence{0};
};

class RenderHandle {
public:
    RenderHandle() = default;
    explicit RenderHandle(std::shared_ptr<RenderJobState> state) : state_(std::move(state)) {}

    void pause();
    void resume();
    void cancel();
    void wait();
    void retarget(FrameRange new_range);

    [[nodiscard]] bool done() const;
    [[nodiscard]] ProgressState state() const;
    [[nodiscard]] RenderReport report() const;

    [[nodiscard]] bool valid() const noexcept {
        return state_ != nullptr;
    }
    [[nodiscard]] bool operator==(const RenderHandle& other) const noexcept {
        return state_ == other.state_;
    }
    [[nodiscard]] bool operator!=(const RenderHandle& other) const noexcept {
        return !(*this == other);
    }
    [[nodiscard]] const std::shared_ptr<RenderJobState>& shared_state() const noexcept {
        return state_;
    }

private:
    std::shared_ptr<RenderJobState> state_{};
};

}  // namespace rookie::nle
