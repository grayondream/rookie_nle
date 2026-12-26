#pragma once

#include <memory>

#include "media/audio_codec_backend.h"

namespace rookie::nle {

class FFmpegAudioDecoder final : public AudioDecoderBackend {
public:
    FFmpegAudioDecoder();
    ~FFmpegAudioDecoder() override;
    FFmpegAudioDecoder(const FFmpegAudioDecoder&) = delete;
    FFmpegAudioDecoder& operator=(const FFmpegAudioDecoder&) = delete;
    FFmpegAudioDecoder(FFmpegAudioDecoder&&) = delete;
    FFmpegAudioDecoder& operator=(FFmpegAudioDecoder&&) = delete;

    [[nodiscard]] AudioCodecBackendKind kind() const noexcept override {
        return AudioCodecBackendKind::FFmpeg;
    }
    base::Status open(const std::filesystem::path& path,
                      const AudioDecodeOptions& options) override;
    [[nodiscard]] bool is_open() const noexcept override;
    [[nodiscard]] const AudioStreamInfo& info() const noexcept override;
    [[nodiscard]] base::Result<std::optional<AudioPcmChunk>> decode_next() override;
    [[nodiscard]] base::Status seek_sample(std::int64_t sample) override;
    void close() noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_{};
};

}  // namespace rookie::nle
