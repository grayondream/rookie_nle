#pragma once

#include <memory>
#include <string>
#include <vector>

#include "media/video_codec_backend.h"

namespace rookie::nle {

[[nodiscard]] std::vector<std::string> ffmpeg_available_hardware_decode_devices();

// Layer 1 implementation: directly wraps FFmpeg's AVFormat/AVCodec/SwsContext decoder session.
class FFmpegVideoDecoder final : public VideoDecoderBackend {
public:
    FFmpegVideoDecoder();
    ~FFmpegVideoDecoder() override;
    FFmpegVideoDecoder(const FFmpegVideoDecoder&) = delete;
    FFmpegVideoDecoder& operator=(const FFmpegVideoDecoder&) = delete;
    FFmpegVideoDecoder(FFmpegVideoDecoder&&) = delete;
    FFmpegVideoDecoder& operator=(FFmpegVideoDecoder&&) = delete;

    [[nodiscard]] VideoCodecBackendKind kind() const noexcept override {
        return VideoCodecBackendKind::FFmpeg;
    }
    base::Status open(const std::filesystem::path& path,
                      const VideoDecodeOptions& options) override;
    [[nodiscard]] bool is_open() const noexcept override;
    [[nodiscard]] const VideoStreamInfo& info() const noexcept override;
    [[nodiscard]] base::Result<std::optional<FrameData>> decode_next() override;
    [[nodiscard]] base::Status seek(FrameNumber frame) override;
    void close() noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_{};
};

}  // namespace rookie::nle
