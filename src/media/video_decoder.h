#pragma once

#include <filesystem>
#include <memory>
#include <optional>

#include "error/result.h"
#include "graph/node.h"
#include "media/video_codec.h"

namespace rookie::nle {

class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();
    VideoDecoder(VideoDecoder&&) noexcept;
    VideoDecoder& operator=(VideoDecoder&&) noexcept;
    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    static base::Result<VideoDecoder> open(const std::filesystem::path& path,
                                           const VideoDecodeOptions& options = {});

    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] const VideoStreamInfo& info() const noexcept;

    // Returns std::nullopt at end of stream.
    [[nodiscard]] base::Result<std::optional<FrameData>> decode_next();

    // Positions the decoder so the next decode_next() returns the requested frame.
    [[nodiscard]] base::Status seek(FrameNumber frame);

    void close() noexcept;

private:
    struct Impl;
    explicit VideoDecoder(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_{};
};

}  // namespace rookie::nle
