#pragma once

#include <memory>

#include "media/video_codec_backend.h"

namespace rookie::nle {

// Layer 1 implementation: directly wraps FFmpeg's AVFormat/AVCodec/SwsContext encoder session.
class FFmpegVideoEncoder final : public VideoEncoderBackend {
public:
    FFmpegVideoEncoder();
    ~FFmpegVideoEncoder() override;
    FFmpegVideoEncoder(const FFmpegVideoEncoder&) = delete;
    FFmpegVideoEncoder& operator=(const FFmpegVideoEncoder&) = delete;
    FFmpegVideoEncoder(FFmpegVideoEncoder&&) = delete;
    FFmpegVideoEncoder& operator=(FFmpegVideoEncoder&&) = delete;

    [[nodiscard]] VideoCodecBackendKind kind() const noexcept override {
        return VideoCodecBackendKind::FFmpeg;
    }
    base::Status open(const std::filesystem::path& path,
                      const VideoEncodeOptions& options) override;
    [[nodiscard]] bool is_open() const noexcept override;
    [[nodiscard]] base::Status write_frame(const FrameData& frame) override;
    [[nodiscard]] base::Status finish() override;
    void close() noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_{};
};

}  // namespace rookie::nle
