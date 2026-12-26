#include "media/video_codec_backend.h"

#include <map>
#include <mutex>
#include <utility>

#include "media/ffmpeg_video_decoder.h"
#include "media/ffmpeg_video_encoder.h"

namespace rookie::nle {
namespace {

using DecoderFactories = std::map<VideoCodecBackendKind, VideoDecoderBackendFactory>;
using EncoderFactories = std::map<VideoCodecBackendKind, VideoEncoderBackendFactory>;

std::mutex& registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

DecoderFactories& decoder_factories() {
    static DecoderFactories factories;
    return factories;
}

EncoderFactories& encoder_factories() {
    static EncoderFactories factories;
    return factories;
}

std::once_flag& builtin_backends_once() {
    static std::once_flag once;
    return once;
}

const char* backend_kind_name(VideoCodecBackendKind kind) {
    switch (kind) {
        case VideoCodecBackendKind::Auto:
            return "auto";
        case VideoCodecBackendKind::FFmpeg:
            return "ffmpeg";
        case VideoCodecBackendKind::VideoToolbox:
            return "videotoolbox";
    }
    return "unknown";
}

VideoCodecBackendKind resolve_auto_decoder_backend() {
    // Future platform backends (e.g. VideoToolbox or RHI hardware decode) can take precedence
    // here when registered; Auto keeps FFmpeg as the portable default.
    return VideoCodecBackendKind::FFmpeg;
}

VideoCodecBackendKind resolve_auto_encoder_backend() {
    return VideoCodecBackendKind::FFmpeg;
}

void ensure_builtin_backends() {
    std::call_once(builtin_backends_once(), []() {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        decoder_factories().try_emplace(
            VideoCodecBackendKind::FFmpeg,
            VideoDecoderBackendFactory([]() -> std::unique_ptr<VideoDecoderBackend> {
                return std::make_unique<FFmpegVideoDecoder>();
            }));
        encoder_factories().try_emplace(
            VideoCodecBackendKind::FFmpeg,
            VideoEncoderBackendFactory([]() -> std::unique_ptr<VideoEncoderBackend> {
                return std::make_unique<FFmpegVideoEncoder>();
            }));
    });
}

}  // namespace

base::Result<std::unique_ptr<VideoDecoderBackend>> create_video_decoder_backend(
    VideoCodecBackendKind kind) {
    ensure_builtin_backends();
    const VideoCodecBackendKind resolved =
        kind == VideoCodecBackendKind::Auto ? resolve_auto_decoder_backend() : kind;
    VideoDecoderBackendFactory factory;
    {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        const auto it = decoder_factories().find(resolved);
        if (it == decoder_factories().end()) {
            return base::Status::errorf(base::ErrorCode::kNotSupported,
                                        "video decoder backend '{}' is not available",
                                        backend_kind_name(resolved));
        }
        factory = it->second;
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "video decoder backend factory is empty");
    }
    std::unique_ptr<VideoDecoderBackend> backend = factory();
    if (backend == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "video decoder backend factory returned null");
    }
    return base::Result<std::unique_ptr<VideoDecoderBackend>>{std::move(backend)};
}

base::Result<std::unique_ptr<VideoEncoderBackend>> create_video_encoder_backend(
    VideoCodecBackendKind kind) {
    ensure_builtin_backends();
    const VideoCodecBackendKind resolved =
        kind == VideoCodecBackendKind::Auto ? resolve_auto_encoder_backend() : kind;
    VideoEncoderBackendFactory factory;
    {
        const std::lock_guard<std::mutex> lock(registry_mutex());
        const auto it = encoder_factories().find(resolved);
        if (it == encoder_factories().end()) {
            return base::Status::errorf(base::ErrorCode::kNotSupported,
                                        "video encoder backend '{}' is not available",
                                        backend_kind_name(resolved));
        }
        factory = it->second;
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "video encoder backend factory is empty");
    }
    std::unique_ptr<VideoEncoderBackend> backend = factory();
    if (backend == nullptr) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "video encoder backend factory returned null");
    }
    return base::Result<std::unique_ptr<VideoEncoderBackend>>{std::move(backend)};
}

base::Status register_video_decoder_backend(VideoCodecBackendKind kind,
                                            VideoDecoderBackendFactory factory) {
    if (kind == VideoCodecBackendKind::Auto) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "video decoder backend 'auto' is not a concrete backend");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "video decoder backend factory is empty");
    }
    const std::lock_guard<std::mutex> lock(registry_mutex());
    decoder_factories()[kind] = std::move(factory);
    return base::Status::success();
}

base::Status register_video_encoder_backend(VideoCodecBackendKind kind,
                                            VideoEncoderBackendFactory factory) {
    if (kind == VideoCodecBackendKind::Auto) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "video encoder backend 'auto' is not a concrete backend");
    }
    if (!factory) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "video encoder backend factory is empty");
    }
    const std::lock_guard<std::mutex> lock(registry_mutex());
    encoder_factories()[kind] = std::move(factory);
    return base::Status::success();
}

void unregister_video_decoder_backend(VideoCodecBackendKind kind) noexcept {
    const std::lock_guard<std::mutex> lock(registry_mutex());
    decoder_factories().erase(kind);
}

void unregister_video_encoder_backend(VideoCodecBackendKind kind) noexcept {
    const std::lock_guard<std::mutex> lock(registry_mutex());
    encoder_factories().erase(kind);
}

bool has_video_decoder_backend(VideoCodecBackendKind kind) {
    ensure_builtin_backends();
    const VideoCodecBackendKind resolved =
        kind == VideoCodecBackendKind::Auto ? resolve_auto_decoder_backend() : kind;
    const std::lock_guard<std::mutex> lock(registry_mutex());
    return decoder_factories().find(resolved) != decoder_factories().end();
}

bool has_video_encoder_backend(VideoCodecBackendKind kind) {
    ensure_builtin_backends();
    const VideoCodecBackendKind resolved =
        kind == VideoCodecBackendKind::Auto ? resolve_auto_encoder_backend() : kind;
    const std::lock_guard<std::mutex> lock(registry_mutex());
    return encoder_factories().find(resolved) != encoder_factories().end();
}

std::vector<std::string> available_video_hardware_decode_devices() {
    ensure_builtin_backends();
    return ffmpeg_available_hardware_decode_devices();
}

}  // namespace rookie::nle
