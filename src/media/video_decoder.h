#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>

#include "error/result.h"
#include "graph/node.h"
#include "media/video_codec.h"

namespace rookie::nle {

class VideoDecoderBackend;

// Layer 2 capability facade: selects a backend from options and delegates all codec work.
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
    [[nodiscard]] VideoCodecBackendKind backend_kind() const noexcept;
    [[nodiscard]] const VideoStreamInfo& info() const noexcept;

    // Returns std::nullopt at end of stream.
    [[nodiscard]] base::Result<std::optional<FrameData>> decode_next();

    // Returns the requested source frame. Decoded frames are cached by frame number; cache hits
    // avoid touching the backend. A first request for a non-zero frame seeks directly to it,
    // forward requests from the current position decode sequentially and fill the cache, and
    // backward cache misses seek and clear the cache.
    [[nodiscard]] base::Result<FrameData> decode_frame(FrameNumber frame);

    // Positions the decoder so the next decode_next() returns the requested frame.
    // Clears the frame cache.
    [[nodiscard]] base::Status seek(FrameNumber frame);

    [[nodiscard]] std::size_t cached_frame_count() const noexcept;

    void close() noexcept;

private:
    struct Cache;
    explicit VideoDecoder(std::unique_ptr<VideoDecoderBackend> backend);

    std::unique_ptr<VideoDecoderBackend> backend_{};
    std::unique_ptr<Cache> cache_{};
    FrameNumber next_frame_{0};
    bool positioned_{false};
};

}  // namespace rookie::nle
