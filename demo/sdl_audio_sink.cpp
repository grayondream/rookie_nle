#include "demo/sdl_audio_sink.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

namespace rookie::nle::demo {
namespace {

constexpr std::int64_t kFallbackFramesPerSecond = 48000;

}  // namespace

SdlAudioSink::~SdlAudioSink() {
    const std::lock_guard<std::mutex> lock(mutex_);
    close_device_locked();
}

void SdlAudioSink::open_device_locked(int sample_rate, int channels) {
    device_rate_ = sample_rate;
    device_channels_ = channels;
    fallback_ = false;
    fallback_started_ = false;
    submitted_frames_ = 0;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        fallback_ = true;
        return;
    }
    SDL_AudioSpec wanted{};
    wanted.freq = sample_rate;
    wanted.format = AUDIO_F32SYS;
    wanted.channels = static_cast<Uint8>(channels);
    wanted.samples = 1024;
    wanted.callback = nullptr;
    SDL_AudioSpec obtained{};
    device_id_ = SDL_OpenAudioDevice(nullptr, 0, &wanted, &obtained, 0);
    if (device_id_ == 0 || obtained.format != AUDIO_F32SYS ||
        obtained.channels != channels || obtained.freq != sample_rate) {
        close_device_locked();
        fallback_ = true;
        return;
    }
    SDL_PauseAudioDevice(device_id_, 0);
}

void SdlAudioSink::close_device_locked() noexcept {
    if (device_id_ != 0) {
        SDL_CloseAudioDevice(device_id_);
        device_id_ = 0;
    }
}

void SdlAudioSink::flush_locked() noexcept {
    if (device_id_ != 0) {
        SDL_ClearQueuedAudio(device_id_);
    }
    submitted_frames_ = 0;
    fallback_started_ = false;
}

base::Status SdlAudioSink::submit(const AudioBuffer& buffer) {
    if (buffer.sample_rate <= 0 || buffer.channels <= 0 ||
        buffer.samples.size() % static_cast<std::size_t>(buffer.channels) != 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "invalid audio buffer format");
    }
    const std::int64_t frames = static_cast<std::int64_t>(
        buffer.samples.size() / static_cast<std::size_t>(buffer.channels));
    if (frames <= 0) {
        return base::Status::success();
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    if (device_id_ == 0 &&
        (device_rate_ != buffer.sample_rate || device_channels_ != buffer.channels ||
         !fallback_)) {
        close_device_locked();
        open_device_locked(buffer.sample_rate, buffer.channels);
    } else if (device_rate_ != buffer.sample_rate || device_channels_ != buffer.channels) {
        flush_locked();
        close_device_locked();
        open_device_locked(buffer.sample_rate, buffer.channels);
    }
    if (fallback_) {
        if (!fallback_started_) {
            fallback_start_ = std::chrono::steady_clock::now();
            fallback_started_ = true;
        }
        submitted_frames_ += frames;
        return base::Status::success();
    }
    const Uint32 bytes = static_cast<Uint32>(buffer.samples.size() * sizeof(float));
    if (SDL_QueueAudio(device_id_, buffer.samples.data(), bytes) != 0) {
        return base::Status::errorf(base::ErrorCode::kIoError,
                                    "failed to queue audio: {}", SDL_GetError());
    }
    submitted_frames_ += frames;
    return base::Status::success();
}

void SdlAudioSink::flush() {
    const std::lock_guard<std::mutex> lock(mutex_);
    flush_locked();
}

std::int64_t SdlAudioSink::played_locked() const {
    if (fallback_) {
        if (!fallback_started_) {
            return 0;
        }
        const auto elapsed = std::chrono::steady_clock::now() - fallback_start_;
        const auto microseconds =
            std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        using Wide = __int128_t;
        const std::int64_t rate = device_rate_ > 0 ? device_rate_ : kFallbackFramesPerSecond;
        const std::int64_t played = static_cast<std::int64_t>(
            (static_cast<Wide>(microseconds) * rate) / 1000000);
        return std::clamp<std::int64_t>(played, 0, submitted_frames_);
    }
    if (device_id_ == 0 || device_channels_ <= 0) {
        return 0;
    }
    const Uint32 queued_bytes = SDL_GetQueuedAudioSize(device_id_);
    const std::int64_t queued_frames = static_cast<std::int64_t>(
        queued_bytes / (sizeof(float) * static_cast<std::size_t>(device_channels_)));
    return std::clamp<std::int64_t>(submitted_frames_ - queued_frames, 0, submitted_frames_);
}

std::int64_t SdlAudioSink::queued_locked() const {
    if (fallback_) {
        return std::clamp<std::int64_t>(submitted_frames_ - played_locked(), 0,
                                        submitted_frames_);
    }
    if (device_id_ == 0 || device_channels_ <= 0) {
        return 0;
    }
    const Uint32 queued_bytes = SDL_GetQueuedAudioSize(device_id_);
    return static_cast<std::int64_t>(
        queued_bytes / (sizeof(float) * static_cast<std::size_t>(device_channels_)));
}

std::int64_t SdlAudioSink::played_samples() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return played_locked();
}

std::int64_t SdlAudioSink::queued_samples() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return queued_locked();
}

}  // namespace rookie::nle::demo
