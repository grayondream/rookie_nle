#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "error/result.h"
#include "graph/node.h"
#include "media/video_codec.h"

namespace rookie::nle {

// Low-level codec backend boundary. Implementations (FFmpeg, VideoToolbox, hardware/RHI, ...)
// directly own platform/FFmpeg session state; VideoDecoder/VideoEncoder only dispatch to them.
class VideoDecoderBackend {
public:
    virtual ~VideoDecoderBackend() = default;

    [[nodiscard]] virtual VideoCodecBackendKind kind() const noexcept = 0;
    virtual base::Status open(const std::filesystem::path& path,
                              const VideoDecodeOptions& options) = 0;
    [[nodiscard]] virtual bool is_open() const noexcept = 0;
    [[nodiscard]] virtual const VideoStreamInfo& info() const noexcept = 0;
    [[nodiscard]] virtual base::Result<std::optional<FrameData>> decode_next() = 0;
    [[nodiscard]] virtual base::Status seek(FrameNumber frame) = 0;
    virtual void close() noexcept = 0;
};

class VideoEncoderBackend {
public:
    virtual ~VideoEncoderBackend() = default;

    [[nodiscard]] virtual VideoCodecBackendKind kind() const noexcept = 0;
    virtual base::Status open(const std::filesystem::path& path,
                              const VideoEncodeOptions& options) = 0;
    [[nodiscard]] virtual bool is_open() const noexcept = 0;
    [[nodiscard]] virtual base::Status write_frame(const FrameData& frame) = 0;
    [[nodiscard]] virtual base::Status finish() = 0;
    virtual void close() noexcept = 0;
};

using VideoDecoderBackendFactory = std::function<std::unique_ptr<VideoDecoderBackend>()>;
using VideoEncoderBackendFactory = std::function<std::unique_ptr<VideoEncoderBackend>()>;

// Creates an unopened backend for `kind`. `Auto` resolves to the preferred registered backend
// (currently FFmpeg); explicit kinds require a registered implementation.
[[nodiscard]] base::Result<std::unique_ptr<VideoDecoderBackend>> create_video_decoder_backend(
    VideoCodecBackendKind kind);
[[nodiscard]] base::Result<std::unique_ptr<VideoEncoderBackend>> create_video_encoder_backend(
    VideoCodecBackendKind kind);

// Extension points for future backends such as VideoToolbox or hardware codec sessions.
[[nodiscard]] base::Status register_video_decoder_backend(VideoCodecBackendKind kind,
                                                          VideoDecoderBackendFactory factory);
[[nodiscard]] base::Status register_video_encoder_backend(VideoCodecBackendKind kind,
                                                          VideoEncoderBackendFactory factory);
void unregister_video_decoder_backend(VideoCodecBackendKind kind) noexcept;
void unregister_video_encoder_backend(VideoCodecBackendKind kind) noexcept;
[[nodiscard]] bool has_video_decoder_backend(VideoCodecBackendKind kind);
[[nodiscard]] bool has_video_encoder_backend(VideoCodecBackendKind kind);

// Detected FFmpeg hardware decode devices usable on the current machine. RHI is not involved
// in codec execution; this reports FFmpeg hardware decode availability only.
[[nodiscard]] std::vector<std::string> available_video_hardware_decode_devices();

}  // namespace rookie::nle
