#include "schedule/render_handle.h"

namespace rookie::nle {

void RenderHandle::pause() {
    if (!state_) {
        return;
    }
    const std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->done || state_->cancel_requested) {
        return;
    }
    state_->paused = true;
    state_->state = ProgressState::Paused;
    state_->cv.notify_all();
}

void RenderHandle::resume() {
    if (!state_) {
        return;
    }
    const std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->done) {
        return;
    }
    state_->paused = false;
    if (state_->state == ProgressState::Paused) {
        state_->state = ProgressState::Running;
    }
    state_->cv.notify_all();
}

void RenderHandle::cancel() {
    if (!state_) {
        return;
    }
    const std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->done) {
        return;
    }
    state_->cancel_requested = true;
    state_->paused = false;
    state_->cv.notify_all();
}

void RenderHandle::wait() {
    if (!state_) {
        return;
    }
    std::unique_lock<std::mutex> lock(state_->mutex);
    state_->cv.wait(lock, [this]() { return state_->done; });
}

void RenderHandle::retarget(FrameRange new_range) {
    if (!state_ || !new_range.valid() || new_range.empty()) {
        return;
    }
    const std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->done || state_->request.mode != RenderMode::Preview) {
        return;
    }
    state_->range = new_range;
    state_->next_frame = new_range.start;
    state_->last_rendered = new_range.start - 1;
    state_->cv.notify_all();
}

bool RenderHandle::done() const {
    if (!state_) {
        return true;
    }
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->done;
}

ProgressState RenderHandle::state() const {
    if (!state_) {
        return ProgressState::Cancelled;
    }
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->state;
}

RenderReport RenderHandle::report() const {
    if (!state_) {
        return {};
    }
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->report;
}

}  // namespace rookie::nle
