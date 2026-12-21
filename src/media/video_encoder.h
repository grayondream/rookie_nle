#pragma once

#include <filesystem>
#include <memory>

#include "error/result.h"
#include "graph/node.h"
#include "media/video_codec.h"

namespace rookie::nle {

class VideoEncoder {
public:
    VideoEncoder();
    ~VideoEncoder();
    VideoEncoder(VideoEncoder&&) noexcept;
    VideoEncoder& operator=(VideoEncoder&&) noexcept;
    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;

    static base::Result<VideoEncoder> open(const std::filesystem::path& path,
                                           const VideoEncodeOptions& options);

    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] base::Status write_frame(const FrameData& frame);
    [[nodiscard]] base::Status finish();
    void close() noexcept;

private:
    struct Impl;
    explicit VideoEncoder(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_{};
};

}  // namespace rookie::nle
