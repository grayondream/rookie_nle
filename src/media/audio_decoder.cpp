#include "media/audio_decoder.h"

#include <utility>

#include "media/audio_codec_backend.h"

namespace rookie::nle {

AudioDecoder::AudioDecoder() = default;
AudioDecoder::~AudioDecoder() = default;
AudioDecoder::AudioDecoder(AudioDecoder&&) noexcept = default;
AudioDecoder& AudioDecoder::operator=(AudioDecoder&&) noexcept = default;
AudioDecoder::AudioDecoder(std::unique_ptr<AudioDecoderBackend> backend)
    : backend_(std::move(backend)) {}

base::Result<AudioDecoder> AudioDecoder::open(const std::filesystem::path& path,
                                              const AudioDecodeOptions& options) {
    auto backend = create_audio_decoder_backend(options.backend);
    if (!backend.ok()) {
        return backend.status();
    }
    const base::Status status = backend.value()->open(path, options);
    if (!status.ok()) {
        return status;
    }
    return AudioDecoder(std::move(backend).value());
}

bool AudioDecoder::is_open() const noexcept {
    return backend_ != nullptr && backend_->is_open();
}

AudioCodecBackendKind AudioDecoder::backend_kind() const noexcept {
    return backend_ != nullptr ? backend_->kind() : AudioCodecBackendKind::Auto;
}

const AudioStreamInfo& AudioDecoder::info() const noexcept {
    static const AudioStreamInfo empty{};
    return backend_ != nullptr ? backend_->info() : empty;
}

base::Result<std::optional<AudioPcmChunk>> AudioDecoder::decode_next() {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio decoder is not open");
    }
    return backend_->decode_next();
}

base::Status AudioDecoder::seek_sample(std::int64_t sample) {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio decoder is not open");
    }
    return backend_->seek_sample(sample);
}

void AudioDecoder::close() noexcept {
    if (backend_ != nullptr) {
        backend_->close();
    }
}

}  // namespace rookie::nle
