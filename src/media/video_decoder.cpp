#include "media/video_decoder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <system_error>
#include <utility>

#include "core/signature.h"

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

Rational rational_from_av(AVRational value) {
    if (value.num <= 0 || value.den <= 0) {
        return Rational{30, 1};
    }
    return Rational{value.num, value.den};
}

}  // namespace

struct VideoDecoder::Impl {
    AVFormatContext* format{nullptr};
    AVCodecContext* codec{nullptr};
    AVStream* stream{nullptr};
    AVPacket* packet{nullptr};
    AVFrame* frame{nullptr};
    SwsContext* sws{nullptr};
    int sws_source_width{0};
    int sws_source_height{0};
    AVPixelFormat sws_source_format{AV_PIX_FMT_NONE};
    int stream_index{-1};
    int output_width{0};
    int output_height{0};
    bool draining{false};
    bool open{false};
    FrameNumber next_frame{0};
    VideoStreamInfo info{};
    VideoDecodeOptions options{};
    std::optional<FrameData> pending{};

    ~Impl() {
        close();
    }

    void close() noexcept {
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
            avformat_close_input(&format);
        }
        stream = nullptr;
        stream_index = -1;
        output_width = 0;
        output_height = 0;
        draining = false;
        open = false;
        next_frame = 0;
        pending.reset();
        info = {};
        options = {};
    }

    base::Status open_input(const std::filesystem::path& path,
                            const VideoDecodeOptions& decode_options) {
        options = decode_options;
        if (path.empty()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument, "video path is empty");
        }
        std::error_code file_error;
        if (!std::filesystem::exists(path, file_error) || file_error) {
            return base::Status::errorf(base::ErrorCode::kNotFound,
                                        "video file does not exist: {}", path.string());
        }
        if (decode_options.target_format != PixelFormat::RGBA8Unorm) {
            return base::Status::error(
                base::ErrorCode::kNotSupported,
                "VideoDecoder currently supports only PixelFormat::RGBA8Unorm output");
        }
        if (decode_options.target_resolution.width < 0 ||
            decode_options.target_resolution.height < 0) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "target resolution must not be negative");
        }
        if (decode_options.stream_index < -1) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "stream index must be -1 or non-negative");
        }

        const std::string filename = path.string();
        int result = avformat_open_input(&format, filename.c_str(), nullptr, nullptr);
        if (result < 0) {
            return av_status(base::ErrorCode::kIoError, "failed to open video input", result);
        }
        result = avformat_find_stream_info(format, nullptr);
        if (result < 0) {
            return av_status(base::ErrorCode::kIoError, "failed to read video stream info", result);
        }

        if (decode_options.stream_index >= 0) {
            if (decode_options.stream_index >= static_cast<int>(format->nb_streams)) {
                return base::Status::errorf(base::ErrorCode::kNotFound,
                                            "stream index {} out of range", decode_options.stream_index);
            }
            stream_index = decode_options.stream_index;
            stream = format->streams[stream_index];
            if (stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "stream {} is not a video stream", stream_index);
            }
        } else {
            result = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
            if (result < 0) {
                return av_status(base::ErrorCode::kNotSupported, "no video stream found", result);
            }
            stream_index = result;
            stream = format->streams[stream_index];
        }

        const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
        if (decoder == nullptr) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "no FFmpeg decoder available for codec '{}'",
                avcodec_get_name(stream->codecpar->codec_id));
        }
        codec = avcodec_alloc_context3(decoder);
        if (codec == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to allocate video decoder context");
        }
        result = avcodec_parameters_to_context(codec, stream->codecpar);
        if (result < 0) {
            return av_status(base::ErrorCode::kInternal,
                             "failed to copy video codec parameters", result);
        }
        codec->pkt_timebase = stream->time_base;
        result = avcodec_open2(codec, decoder, nullptr);
        if (result < 0) {
            return av_status(base::ErrorCode::kNotSupported, "failed to open video decoder", result);
        }

        packet = av_packet_alloc();
        frame = av_frame_alloc();
        if (packet == nullptr || frame == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to allocate FFmpeg decode buffers");
        }

        info.stream_index = stream_index;
        info.codec_name = avcodec_get_name(stream->codecpar->codec_id);
        info.resolution = {stream->codecpar->width, stream->codecpar->height};
        if (!info.resolution.valid()) {
            info.resolution = {codec->width, codec->height};
        }
        if (!info.resolution.valid()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "video stream has invalid resolution");
        }
        const AVRational guessed = av_guess_frame_rate(format, stream, nullptr);
        info.frame_rate = rational_from_av(guessed.num > 0 ? guessed : stream->avg_frame_rate);
        info.output_format = PixelFormat::RGBA8Unorm;
        info.frame_count = stream->nb_frames > 0 ? static_cast<FrameNumber>(stream->nb_frames) : 0;
        if (format->duration != AV_NOPTS_VALUE && format->duration >= 0) {
            info.duration_ms = av_rescale_q(format->duration, AV_TIME_BASE_Q, AVRational{1, 1000});
        } else if (stream->duration != AV_NOPTS_VALUE && stream->duration >= 0) {
            info.duration_ms = av_rescale_q(stream->duration, stream->time_base, AVRational{1, 1000});
        }

        output_width = decode_options.target_resolution.valid()
                           ? decode_options.target_resolution.width
                           : info.resolution.width;
        output_height = decode_options.target_resolution.valid()
                            ? decode_options.target_resolution.height
                            : info.resolution.height;
        if (output_width <= 0 || output_height <= 0) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "invalid decoder output resolution");
        }
        open = true;
        return base::Status::success();
    }

    base::Result<bool> decode_raw_frame() {
        while (true) {
            av_frame_unref(frame);
            int result = avcodec_receive_frame(codec, frame);
            if (result == 0) {
                return true;
            }
            if (result == AVERROR_EOF) {
                return false;
            }
            if (result != AVERROR(EAGAIN)) {
                return av_status(base::ErrorCode::kIoError, "failed to decode video frame", result);
            }
            if (draining) {
                return false;
            }

            while (true) {
                result = av_read_frame(format, packet);
                if (result == AVERROR_EOF) {
                    draining = true;
                    result = avcodec_send_packet(codec, nullptr);
                    if (result < 0 && result != AVERROR_EOF && result != AVERROR(EAGAIN)) {
                        return av_status(base::ErrorCode::kIoError,
                                         "failed to flush video decoder", result);
                    }
                    break;
                }
                if (result < 0) {
                    return av_status(base::ErrorCode::kIoError, "failed to read video packet",
                                     result);
                }
                if (packet->stream_index != stream_index) {
                    av_packet_unref(packet);
                    continue;
                }
                result = avcodec_send_packet(codec, packet);
                av_packet_unref(packet);
                if (result < 0 && result != AVERROR_EOF && result != AVERROR(EAGAIN)) {
                    return av_status(base::ErrorCode::kIoError, "failed to submit video packet",
                                     result);
                }
                break;
            }
        }
    }

    base::Result<FrameData> convert_frame(FrameNumber source_frame) {
        if (frame->width <= 0 || frame->height <= 0 || frame->format < 0) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "decoded frame has invalid format");
        }
        const AVPixelFormat source_format = static_cast<AVPixelFormat>(frame->format);
        if (sws == nullptr || sws_source_width != frame->width ||
            sws_source_height != frame->height || sws_source_format != source_format) {
            if (sws != nullptr) {
                sws_freeContext(sws);
                sws = nullptr;
            }
            sws = sws_getContext(frame->width, frame->height, source_format, output_width,
                                 output_height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr,
                                 nullptr);
            if (sws == nullptr) {
                return base::Status::error(
                    base::ErrorCode::kNotSupported,
                    "failed to create FFmpeg RGBA conversion context");
            }
            sws_source_width = frame->width;
            sws_source_height = frame->height;
            sws_source_format = source_format;
        }

        FrameData data;
        data.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm,
                             {output_width, output_height}, Timebase{info.frame_rate}};
        data.source_frame = source_frame;
        data.bytes.assign(static_cast<std::size_t>(output_width) *
                              static_cast<std::size_t>(output_height) * 4,
                          0);
        std::uint8_t* destination[4] = {data.bytes.data(), nullptr, nullptr, nullptr};
        int destination_linesize[4] = {output_width * 4, 0, 0, 0};
        const int scaled = sws_scale(sws, frame->data, frame->linesize, 0, frame->height,
                                     destination, destination_linesize);
        if (scaled <= 0) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to convert decoded frame to RGBA");
        }
        ContentHasher hasher;
        hasher.add_string(info.codec_name);
        hasher.add_i64(source_frame);
        hasher.add_i64(output_width);
        hasher.add_i64(output_height);
        hasher.add_bytes(data.bytes);
        data.content_signature = hasher.finish();
        return data;
    }

    FrameNumber source_frame_number() const {
        int64_t timestamp = frame->best_effort_timestamp;
        if (timestamp == AV_NOPTS_VALUE) {
            timestamp = frame->pts;
        }
        if (timestamp == AV_NOPTS_VALUE || !stream->time_base.num || !stream->time_base.den ||
            info.frame_rate.num <= 0 || info.frame_rate.den <= 0) {
            return next_frame;
        }
        if (stream->start_time != AV_NOPTS_VALUE) {
            timestamp -= stream->start_time;
        }
        const double seconds = static_cast<double>(timestamp) * av_q2d(stream->time_base);
        const double fps = static_cast<double>(info.frame_rate.num) /
                           static_cast<double>(info.frame_rate.den);
        return static_cast<FrameNumber>(std::llround(seconds * fps));
    }
};

VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() = default;
VideoDecoder::VideoDecoder(VideoDecoder&&) noexcept = default;
VideoDecoder& VideoDecoder::operator=(VideoDecoder&&) noexcept = default;
VideoDecoder::VideoDecoder(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

base::Result<VideoDecoder> VideoDecoder::open(const std::filesystem::path& path,
                                              const VideoDecodeOptions& options) {
    auto impl = std::make_unique<Impl>();
    const base::Status status = impl->open_input(path, options);
    if (!status.ok()) {
        return status;
    }
    return VideoDecoder(std::move(impl));
}

bool VideoDecoder::is_open() const noexcept {
    return impl_ != nullptr && impl_->open;
}

const VideoStreamInfo& VideoDecoder::info() const noexcept {
    static const VideoStreamInfo empty{};
    return impl_ != nullptr ? impl_->info : empty;
}

base::Result<std::optional<FrameData>> VideoDecoder::decode_next() {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video decoder is not open");
    }
    if (impl_->pending.has_value()) {
        FrameData data = std::move(*impl_->pending);
        impl_->pending.reset();
        return std::optional<FrameData>{std::move(data)};
    }
    auto decoded = impl_->decode_raw_frame();
    if (!decoded.ok()) {
        return decoded.status();
    }
    if (!decoded.value()) {
        return std::optional<FrameData>{};
    }
    auto data = impl_->convert_frame(impl_->next_frame);
    if (!data.ok()) {
        return data.status();
    }
    const FrameNumber frame_number = impl_->source_frame_number();
    impl_->next_frame = std::max(impl_->next_frame + 1, frame_number + 1);
    data.value().source_frame = frame_number;
    return std::optional<FrameData>{std::move(data).value()};
}

base::Status VideoDecoder::seek(FrameNumber frame) {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video decoder is not open");
    }
    if (frame < 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "seek target frame is negative");
    }
    if (impl_->info.frame_count > 0 && frame >= impl_->info.frame_count) {
        return base::Status::errorf(base::ErrorCode::kOutOfRange,
                                    "seek target frame {} is out of range", frame);
    }
    const AVRational frame_duration{static_cast<int>(impl_->info.frame_rate.den),
                                    static_cast<int>(impl_->info.frame_rate.num)};
    const std::int64_t timestamp =
        av_rescale_q(frame, frame_duration, impl_->stream->time_base);
    int result = av_seek_frame(impl_->format, impl_->stream_index, timestamp, AVSEEK_FLAG_BACKWARD);
    if (result < 0) {
        return av_status(base::ErrorCode::kOutOfRange, "failed to seek video", result);
    }
    avcodec_flush_buffers(impl_->codec);
    impl_->draining = false;
    impl_->pending.reset();
    impl_->next_frame = frame;

    while (true) {
        auto decoded = impl_->decode_raw_frame();
        if (!decoded.ok()) {
            return decoded.status();
        }
        if (!decoded.value()) {
            return base::Status::errorf(base::ErrorCode::kOutOfRange,
                                        "cannot seek to frame {}: end of stream", frame);
        }
        const FrameNumber current = impl_->source_frame_number();
        if (current < frame) {
            continue;
        }
        if (current > frame) {
            return base::Status::errorf(base::ErrorCode::kOutOfRange,
                                        "seek to frame {} overshot to frame {}", frame, current);
        }
        auto data = impl_->convert_frame(frame);
        if (!data.ok()) {
            return data.status();
        }
        impl_->pending = std::move(data).value();
        impl_->next_frame = frame + 1;
        return base::Status::success();
    }
}

void VideoDecoder::close() noexcept {
    if (impl_ != nullptr) {
        impl_->close();
    }
}

}  // namespace rookie::nle
