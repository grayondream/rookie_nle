#include "media/video_encoder.h"

#include <utility>

#include "media/video_codec_backend.h"

namespace rookie::nle {

VideoEncoder::VideoEncoder() = default;
VideoEncoder::~VideoEncoder() = default;
VideoEncoder::VideoEncoder(VideoEncoder&&) noexcept = default;
VideoEncoder& VideoEncoder::operator=(VideoEncoder&&) noexcept = default;
VideoEncoder::VideoEncoder(std::unique_ptr<VideoEncoderBackend> backend)
    : backend_(std::move(backend)) {}

base::Result<VideoEncoder> VideoEncoder::open(const std::filesystem::path& path,
                                              const VideoEncodeOptions& options) {
    auto backend = create_video_encoder_backend(options.backend);
    if (!backend.ok()) {
        return backend.status();
    }
    const base::Status status = backend.value()->open(path, options);
    if (!status.ok()) {
        return status;
    }
    return VideoEncoder(std::move(backend).value());
}

bool VideoEncoder::is_open() const noexcept {
    return backend_ != nullptr && backend_->is_open();
}

VideoCodecBackendKind VideoEncoder::backend_kind() const noexcept {
    return backend_ != nullptr ? backend_->kind() : VideoCodecBackendKind::Auto;
}

base::Status VideoEncoder::write_frame(const FrameData& frame) {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video encoder is not open");
    }
    return backend_->write_frame(frame);
}

base::Status VideoEncoder::finish() {
    if (backend_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video encoder is not open");
    }
    return backend_->finish();
}

void VideoEncoder::close() noexcept {
    if (backend_ != nullptr) {
        backend_->close();
    }
}

}  // namespace rookie::nle
