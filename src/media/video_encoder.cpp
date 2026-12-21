#include "media/video_encoder.h"

#include <array>
#include <cstdint>
#include <string>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libswscale/swscale.h>
}

namespace rookie::nle {
namespace {

std::string av_error_text(int error_code) {
    std::array<char, AV_ERROR_MAX_STRING_SIZE> buffer{};
    if (av_strerror(error_code, buffer.data(), buffer.size()) < 0) {
        return "ffmpeg error " + std::to_string(error_code);
    }
    return std::string(buffer.data());
}

base::Status av_status(base::ErrorCode code, const char* operation, int error_code) {
    return base::Status::errorf(code, "{}: {}", operation, av_error_text(error_code));
}

}  // namespace

struct VideoEncoder::Impl {
    AVFormatContext* format{nullptr};
    AVCodecContext* codec{nullptr};
    AVStream* stream{nullptr};
    AVFrame* frame{nullptr};
    AVPacket* packet{nullptr};
    SwsContext* sws{nullptr};
    VideoEncodeOptions options{};
    std::filesystem::path output_path{};
    std::int64_t next_pts{0};
    bool header_written{false};
    bool finished{false};

    ~Impl() {
        if (header_written) {
            (void)flush_and_write_trailer();
        }
        release();
    }

    void release() noexcept {
        if (sws != nullptr) {
            sws_freeContext(sws);
            sws = nullptr;
        }
        if (frame != nullptr) {
            av_frame_free(&frame);
        }
        if (packet != nullptr) {
            av_packet_free(&packet);
        }
        if (codec != nullptr) {
            avcodec_free_context(&codec);
        }
        if (format != nullptr) {
            if (format->pb != nullptr) {
                avio_closep(&format->pb);
            }
            avformat_free_context(format);
            format = nullptr;
        }
        stream = nullptr;
        header_written = false;
        next_pts = 0;
    }

    base::Status open_output(const std::filesystem::path& path,
                             const VideoEncodeOptions& encode_options) {
        options = encode_options;
        output_path = path;
        if (path.empty()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument, "video output path is empty");
        }
        if (!options.resolution.valid()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "video resolution must be positive");
        }
        if ((options.resolution.width % 2) != 0 || (options.resolution.height % 2) != 0) {
            return base::Status::error(
                base::ErrorCode::kInvalidArgument,
                "video resolution must be even for YUV420P encoding");
        }
        if (!options.frame_rate.valid() || options.frame_rate.num <= 0) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "video frame rate must be positive");
        }
        if (options.codec.empty()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "video codec name is empty");
        }
        if (options.input_format != PixelFormat::RGBA8Unorm) {
            return base::Status::error(
                base::ErrorCode::kNotSupported,
                "VideoEncoder currently supports only PixelFormat::RGBA8Unorm input");
        }
        if (options.bitrate <= 0) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "video bitrate must be positive");
        }

        const std::string filename = path.string();
        int result = avformat_alloc_output_context2(&format, nullptr, nullptr, filename.c_str());
        if (result < 0 || format == nullptr) {
            return base::Status::error(base::ErrorCode::kNotSupported,
                                       "cannot determine output container format");
        }
        const AVCodec* encoder = avcodec_find_encoder_by_name(options.codec.c_str());
        if (encoder == nullptr) {
            return base::Status::errorf(base::ErrorCode::kNotSupported,
                                        "no FFmpeg encoder available for codec '{}'",
                                        options.codec);
        }
        stream = avformat_new_stream(format, nullptr);
        if (stream == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to create video output stream");
        }
        codec = avcodec_alloc_context3(encoder);
        if (codec == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to allocate video encoder context");
        }
        codec->width = options.resolution.width;
        codec->height = options.resolution.height;
        codec->time_base = AVRational{static_cast<int>(options.frame_rate.den),
                                      static_cast<int>(options.frame_rate.num)};
        codec->framerate = AVRational{static_cast<int>(options.frame_rate.num),
                                      static_cast<int>(options.frame_rate.den)};
        codec->pix_fmt = AV_PIX_FMT_YUV420P;
        codec->bit_rate = options.bitrate;
        codec->gop_size = options.gop_size > 0 ? options.gop_size : 12;
        codec->max_b_frames = 0;
        if ((format->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
            codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        result = avcodec_open2(codec, encoder, nullptr);
        if (result < 0) {
            return av_status(base::ErrorCode::kNotSupported, "failed to open video encoder", result);
        }
        result = avcodec_parameters_from_context(stream->codecpar, codec);
        if (result < 0) {
            return av_status(base::ErrorCode::kInternal, "failed to copy video codec parameters",
                             result);
        }
        stream->time_base = codec->time_base;
        stream->avg_frame_rate = codec->framerate;
        stream->r_frame_rate = codec->framerate;

        result = avio_open(&format->pb, filename.c_str(), AVIO_FLAG_WRITE);
        if (result < 0) {
            return av_status(base::ErrorCode::kIoError, "failed to open video output file", result);
        }
        result = avformat_write_header(format, nullptr);
        if (result < 0) {
            return av_status(base::ErrorCode::kIoError, "failed to write video header", result);
        }

        frame = av_frame_alloc();
        packet = av_packet_alloc();
        if (frame == nullptr || packet == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to allocate FFmpeg encode buffers");
        }
        frame->format = AV_PIX_FMT_YUV420P;
        frame->width = codec->width;
        frame->height = codec->height;
        result = av_frame_get_buffer(frame, 32);
        if (result < 0) {
            return av_status(base::ErrorCode::kInternal, "failed to allocate video frame buffer",
                             result);
        }
        sws = sws_getContext(options.resolution.width, options.resolution.height, AV_PIX_FMT_RGBA,
                             options.resolution.width, options.resolution.height,
                             AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (sws == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to create RGBA to YUV420P conversion context");
        }
        header_written = true;
        return base::Status::success();
    }

    base::Status drain_packets() {
        while (true) {
            int result = avcodec_receive_packet(codec, packet);
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
                return base::Status::success();
            }
            if (result < 0) {
                return av_status(base::ErrorCode::kIoError, "failed to encode video packet",
                                 result);
            }
            packet->stream_index = stream->index;
            av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
            result = av_interleaved_write_frame(format, packet);
            av_packet_unref(packet);
            if (result < 0) {
                return av_status(base::ErrorCode::kIoError, "failed to write video packet", result);
            }
        }
    }

    base::Status flush_and_write_trailer() {
        if (!header_written) {
            return base::Status::success();
        }
        int result = avcodec_send_frame(codec, nullptr);
        if (result < 0 && result != AVERROR_EOF) {
            return av_status(base::ErrorCode::kIoError, "failed to flush video encoder", result);
        }
        base::Status status = drain_packets();
        if (!status.ok()) {
            return status;
        }
        result = av_write_trailer(format);
        if (result < 0) {
            return av_status(base::ErrorCode::kIoError, "failed to write video trailer", result);
        }
        header_written = false;
        return base::Status::success();
    }
};

VideoEncoder::VideoEncoder() = default;
VideoEncoder::~VideoEncoder() = default;
VideoEncoder::VideoEncoder(VideoEncoder&&) noexcept = default;
VideoEncoder& VideoEncoder::operator=(VideoEncoder&&) noexcept = default;
VideoEncoder::VideoEncoder(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

base::Result<VideoEncoder> VideoEncoder::open(const std::filesystem::path& path,
                                              const VideoEncodeOptions& options) {
    auto impl = std::make_unique<Impl>();
    const base::Status status = impl->open_output(path, options);
    if (!status.ok()) {
        return status;
    }
    return VideoEncoder(std::move(impl));
}

bool VideoEncoder::is_open() const noexcept {
    return impl_ != nullptr && impl_->header_written;
}

base::Status VideoEncoder::write_frame(const FrameData& frame) {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video encoder is not open");
    }
    if (frame.desc.resolution != impl_->options.resolution ||
        frame.desc.format != impl_->options.input_format) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "frame format or resolution does not match encoder options");
    }
    const std::size_t expected_bytes =
        static_cast<std::size_t>(impl_->options.resolution.width) *
        static_cast<std::size_t>(impl_->options.resolution.height) * 4;
    if (frame.bytes.size() != expected_bytes) {
        return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                    "frame byte size {} does not match expected {}", frame.bytes.size(),
                                    expected_bytes);
    }
    int result = av_frame_make_writable(impl_->frame);
    if (result < 0) {
        return av_status(base::ErrorCode::kInternal, "failed to make video frame writable", result);
    }
    const std::uint8_t* source_data[4] = {frame.bytes.data(), nullptr, nullptr, nullptr};
    const int source_linesize[4] = {impl_->options.resolution.width * 4, 0, 0, 0};
    const int scaled = sws_scale(impl_->sws, source_data, source_linesize, 0,
                                 impl_->options.resolution.height, impl_->frame->data,
                                 impl_->frame->linesize);
    if (scaled <= 0) {
        return base::Status::error(base::ErrorCode::kInternal,
                                   "failed to convert frame to YUV420P");
    }
    impl_->frame->pts = impl_->next_pts++;
    result = avcodec_send_frame(impl_->codec, impl_->frame);
    if (result < 0 && result != AVERROR_EOF) {
        return av_status(base::ErrorCode::kIoError, "failed to submit video frame", result);
    }
    return impl_->drain_packets();
}

base::Status VideoEncoder::finish() {
    if (impl_ == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video encoder is not open");
    }
    if (impl_->finished) {
        return base::Status::success();
    }
    if (!impl_->header_written) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video encoder is not open");
    }
    const base::Status status = impl_->flush_and_write_trailer();
    if (!status.ok()) {
        return status;
    }
    impl_->finished = true;
    impl_->release();
    return base::Status::success();
}

void VideoEncoder::close() noexcept {
    if (impl_ != nullptr) {
        impl_->release();
    }
}

}  // namespace rookie::nle
