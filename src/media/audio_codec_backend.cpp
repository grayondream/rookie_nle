#include "media/audio_codec_backend.h"

#include <map>
#include <mutex>
#include <utility>

#include "media/ffmpeg_audio_decoder.h"

namespace rookie::nle {
namespace {

using AudioDecoderFactories = std::map<AudioCodecBackendKind, AudioDecoderBackendFactory>;

std::mutex& registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

AudioDecoderFactories& decoder_factories() {
    static AudioDecoderFactories factories;
    return factories;
}

std::once_flag& builtin_backends_once() {
    static std::once_flag once;
    return once;
}

AudioCodecBackendKind resolve_auto_audio_decoder_backend() {
    return AudioCodecBackendKind::FFmpeg;
}

const char* backend_kind_name(AudioCodecBackendKind kind) {
    switch (kind) {
        case AudioCodecBackendKind::Auto:
            return "auto";
        case AudioCodecBackendKind::FFmpeg:
            return "ffmpeg";
    }
    return "unknown";
}

void ensure_builtin_backends() {
    std::call_once(builtin_backends_once(), []() {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        decoder_factories().try_emplace(
            AudioCodecBackendKind::FFmpeg,
            AudioDecoderBackendFactory([]() -> std::unique_ptr<AudioDecoderBackend> {
                return std::make_unique<FFmpegAudioDecoder>();
            }));
    });
}

}  // namespace

base::Result<std::unique_ptr<AudioDecoderBackend>> create_audio_decoder_backend(
    AudioCodecBackendKind kind) {
    ensure_builtin_backends();
    const AudioCodecBackendKind resolved =
        kind == AudioCodecBackendKind::Auto ? resolve_auto_audio_decoder_backend() : kind;
    AudioDecoderBackendFactory factory;
    {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        const auto iterator = decoder_factories().find(resolved);
        if (iterator == decoder_factories().end()) {
            return base::Status::errorf(base::ErrorCode::kNotSupported,
                                        "audio decoder backend '{}' is not available",
                                        backend_kind_name(resolved));
        }
        factory = iterator->second;
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "audio decoder backend factory is empty");
    }
    std::unique_ptr<AudioDecoderBackend> backend = factory();
    if (backend == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "audio decoder backend factory returned null");
    }
    return base::Result<std::unique_ptr<AudioDecoderBackend>>{std::move(backend)};
}

base::Status register_audio_decoder_backend(AudioCodecBackendKind kind,
                                            AudioDecoderBackendFactory factory) {
    if (kind == AudioCodecBackendKind::Auto) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio decoder backend 'auto' is not a concrete backend");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio decoder backend factory is empty");
    }
    const std::lock_guard<std::mutex> lock(registry_mutex());
    decoder_factories()[kind] = std::move(factory);
    return base::Status::success();
}

void unregister_audio_decoder_backend(AudioCodecBackendKind kind) noexcept {
    const std::lock_guard<std::mutex> lock(registry_mutex());
    decoder_factories().erase(kind);
}

bool has_audio_decoder_backend(AudioCodecBackendKind kind) {
    ensure_builtin_backends();
    const AudioCodecBackendKind resolved =
        kind == AudioCodecBackendKind::Auto ? resolve_auto_audio_decoder_backend() : kind;
    const std::lock_guard<std::mutex> lock(registry_mutex());
    return decoder_factories().find(resolved) != decoder_factories().end();
}

}  // namespace rookie::nle
