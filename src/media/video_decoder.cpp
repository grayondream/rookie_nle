#include "media/video_decoder.h"

#include <utility>

#include "media/video_codec_backend.h"

namespace rookie::nle {

VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() = default;
VideoDecoder::VideoDecoder(VideoDecoder&&) noexcept = default;
VideoDecoder& VideoDecoder::operator=(VideoDecoder&&) noexcept = default;
VideoDecoder::VideoDecoder(std::unique_ptr<VideoDecoderBackend> backend)
    : backend_(std::move(backend)) {}

base::Result<VideoDecoder> VideoDecoder::open(const std::filesystem::path& path,
                                              const VideoDecodeOptions& options) {
    auto backend = create_video_decoder_backend(options.backend);
    if (!backend.ok()) {
        return backend.status();
    }
    const base::Status status = backend.value()->open(path, options);
    if (!status.ok()) {
        return status;
    }
    return VideoDecoder(std::move(backend).value());
}

bool VideoDecoder::is_open() const noexcept {
    return backend_ != nullptr && backend_->is_open();
}

VideoCodecBackendKind VideoDecoder::backend_kind() const noexcept {
    return backend_ != nullptr ? backend_->kind() : VideoCodecBackendKind::Auto;
}

const VideoStreamInfo& VideoDecoder::info() const noexcept {
    static const VideoStreamInfo empty{};
    return backend_ != nullptr ? backend_->info() : empty;
}

base::Result<std::optional<FrameData>> VideoDecoder::decode_next() {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video decoder is not open");
    }
    return backend_->decode_next();
}

base::Status VideoDecoder::seek(FrameNumber frame) {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video decoder is not open");
    }
    return backend_->seek(frame);
}

void VideoDecoder::close() noexcept {
    if (backend_ != nullptr) {
        backend_->close();
    }
}

}  // namespace rookie::nle
