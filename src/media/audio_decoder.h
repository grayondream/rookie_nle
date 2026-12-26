#pragma once

#include <filesystem>
#include <memory>
#include <optional>

#include "error/result.h"
#include "media/audio_codec.h"

namespace rookie::nle {

class AudioDecoderBackend;

class AudioDecoder {
public:
    AudioDecoder();
    ~AudioDecoder();
    AudioDecoder(AudioDecoder&&) noexcept;
    AudioDecoder& operator=(AudioDecoder&&) noexcept;
    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;

    static base::Result<AudioDecoder> open(const std::filesystem::path& path,
                                           const AudioDecodeOptions& options = {});

    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] AudioCodecBackendKind backend_kind() const noexcept;
    [[nodiscard]] const AudioStreamInfo& info() const noexcept;

    // Returns std::nullopt at end of stream.
    [[nodiscard]] base::Result<std::optional<AudioPcmChunk>> decode_next();

    // Positions the decoder near the requested output sample.
    [[nodiscard]] base::Status seek_sample(std::int64_t sample);

    void close() noexcept;

private:
    explicit AudioDecoder(std::unique_ptr<AudioDecoderBackend> backend);

    std::unique_ptr<AudioDecoderBackend> backend_{};
};

}  // namespace rookie::nle
