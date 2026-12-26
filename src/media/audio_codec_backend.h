#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

#include "error/result.h"
#include "media/audio_codec.h"

namespace rookie::nle {

class AudioDecoderBackend {
public:
    virtual ~AudioDecoderBackend() = default;

    [[nodiscard]] virtual AudioCodecBackendKind kind() const noexcept = 0;
    virtual base::Status open(const std::filesystem::path& path,
                              const AudioDecodeOptions& options) = 0;
    [[nodiscard]] virtual bool is_open() const noexcept = 0;
    [[nodiscard]] virtual const AudioStreamInfo& info() const noexcept = 0;
    [[nodiscard]] virtual base::Result<std::optional<AudioPcmChunk>> decode_next() = 0;
    [[nodiscard]] virtual base::Status seek_sample(std::int64_t sample) = 0;
    virtual void close() noexcept = 0;
};

using AudioDecoderBackendFactory = std::function<std::unique_ptr<AudioDecoderBackend>()>;

[[nodiscard]] base::Result<std::unique_ptr<AudioDecoderBackend>> create_audio_decoder_backend(
    AudioCodecBackendKind kind);
[[nodiscard]] base::Status register_audio_decoder_backend(AudioCodecBackendKind kind,
                                                          AudioDecoderBackendFactory factory);
void unregister_audio_decoder_backend(AudioCodecBackendKind kind) noexcept;
[[nodiscard]] bool has_audio_decoder_backend(AudioCodecBackendKind kind);

}  // namespace rookie::nle
