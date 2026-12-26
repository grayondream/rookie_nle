#include "media/ffmpeg_video_decoder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "core/signature.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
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

struct HardwareDecodeCandidate {
    AVHWDeviceType device_type{AV_HWDEVICE_TYPE_NONE};
    AVPixelFormat pixel_format{AV_PIX_FMT_NONE};
};

bool is_hardware_decode_device(AVHWDeviceType type) {
    switch (type) {
        case AV_HWDEVICE_TYPE_VDPAU:
        case AV_HWDEVICE_TYPE_CUDA:
        case AV_HWDEVICE_TYPE_VAAPI:
        case AV_HWDEVICE_TYPE_DXVA2:
        case AV_HWDEVICE_TYPE_QSV:
        case AV_HWDEVICE_TYPE_VIDEOTOOLBOX:
        case AV_HWDEVICE_TYPE_D3D11VA:
        case AV_HWDEVICE_TYPE_MEDIACODEC:
        case AV_HWDEVICE_TYPE_D3D12VA:
        case AV_HWDEVICE_TYPE_VULKAN:
            return true;
        default:
            return false;
    }
}

int hardware_device_priority(AVHWDeviceType type) {
#if defined(_WIN32)
    switch (type) {
        case AV_HWDEVICE_TYPE_D3D11VA:
            return 0;
        case AV_HWDEVICE_TYPE_DXVA2:
            return 1;
        case AV_HWDEVICE_TYPE_QSV:
            return 2;
        case AV_HWDEVICE_TYPE_D3D12VA:
            return 3;
        case AV_HWDEVICE_TYPE_CUDA:
            return 4;
        case AV_HWDEVICE_TYPE_VULKAN:
            return 5;
        default:
            return 100;
    }
#elif defined(__APPLE__)
    return type == AV_HWDEVICE_TYPE_VIDEOTOOLBOX ? 0 : 100;
#elif defined(__ANDROID__)
    return type == AV_HWDEVICE_TYPE_MEDIACODEC ? 0 : 100;
#else
    switch (type) {
        case AV_HWDEVICE_TYPE_VAAPI:
            return 0;
        case AV_HWDEVICE_TYPE_QSV:
            return 1;
        case AV_HWDEVICE_TYPE_VDPAU:
            return 2;
        case AV_HWDEVICE_TYPE_CUDA:
            return 3;
        case AV_HWDEVICE_TYPE_VULKAN:
            return 4;
        case AV_HWDEVICE_TYPE_MEDIACODEC:
            return 5;
        default:
            return 100;
    }
#endif
}

std::vector<HardwareDecodeCandidate> hardware_decode_candidates(const AVCodec* decoder) {
    std::vector<HardwareDecodeCandidate> candidates;
    if (decoder == nullptr) {
        return candidates;
    }
    for (int index = 0;; ++index) {
        const AVCodecHWConfig* config = avcodec_get_hw_config(decoder, index);
        if (config == nullptr) {
            break;
        }
        if (config->device_type == AV_HWDEVICE_TYPE_NONE ||
            config->pix_fmt == AV_PIX_FMT_NONE ||
            (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) == 0) {
            continue;
        }
        const bool duplicate = std::any_of(
            candidates.begin(), candidates.end(),
            [config](const HardwareDecodeCandidate& candidate) {
                return candidate.device_type == config->device_type;
            });
        if (!duplicate) {
            candidates.push_back(
                HardwareDecodeCandidate{config->device_type, config->pix_fmt});
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const HardwareDecodeCandidate& lhs,
                        const HardwareDecodeCandidate& rhs) {
                         return hardware_device_priority(lhs.device_type) <
                                hardware_device_priority(rhs.device_type);
                     });
    return candidates;
}

}  // namespace

std::vector<std::string> ffmpeg_available_hardware_decode_devices() {
    static const std::vector<std::string> devices = []() {
        std::vector<std::pair<int, std::string>> found;
        for (AVHWDeviceType type = av_hwdevice_iterate_types(AV_HWDEVICE_TYPE_NONE);
             type != AV_HWDEVICE_TYPE_NONE;
             type = av_hwdevice_iterate_types(type)) {
            if (!is_hardware_decode_device(type)) {
                continue;
            }
            const char* name = av_hwdevice_get_type_name(type);
            if (name == nullptr || *name == '\0') {
                continue;
            }
            AVBufferRef* device = nullptr;
            const int result = av_hwdevice_ctx_create(&device, type, nullptr, nullptr, 0);
            if (result == 0 && device != nullptr) {
                found.emplace_back(hardware_device_priority(type), name);
                av_buffer_unref(&device);
            } else if (device != nullptr) {
                av_buffer_unref(&device);
            }
        }
        std::stable_sort(found.begin(), found.end(),
                         [](const auto& lhs, const auto& rhs) {
                             return lhs.first < rhs.first;
                         });
        std::vector<std::string> names;
        names.reserve(found.size());
        for (const auto& entry : found) {
            names.push_back(entry.second);
        }
        return names;
    }();
    return devices;
}

struct FFmpegVideoDecoder::Impl {
    AVFormatContext* format{nullptr};
    AVCodecContext* codec{nullptr};
    AVStream* stream{nullptr};
    AVPacket* packet{nullptr};
    AVFrame* frame{nullptr};
    AVFrame* converted_frame{nullptr};
    AVFrame* active_frame{nullptr};
    SwsContext* sws{nullptr};
    int sws_source_width{0};
    int sws_source_height{0};
    AVPixelFormat sws_source_format{AV_PIX_FMT_NONE};
    AVPixelFormat hardware_pixel_format{AV_PIX_FMT_NONE};
    int stream_index{-1};
    int output_width{0};
    int output_height{0};
    bool draining{false};
    bool open{false};
    bool hardware_decode{false};
    FrameNumber next_frame{0};
    std::string hardware_device{};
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
        active_frame = nullptr;
        if (converted_frame != nullptr) {
            av_frame_free(&converted_frame);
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
        hardware_decode = false;
        hardware_pixel_format = AV_PIX_FMT_NONE;
        hardware_device.clear();
        next_frame = 0;
        pending.reset();
        info = {};
        options = {};
    }

    static AVPixelFormat select_hardware_format(AVCodecContext* context,
                                                 const AVPixelFormat* formats) {
        auto* self = static_cast<Impl*>(context->opaque);
        if (self == nullptr) {
            return AV_PIX_FMT_NONE;
        }
        for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
            if (*format == self->hardware_pixel_format) {
                return *format;
            }
        }
        return AV_PIX_FMT_NONE;
    }

    base::Status open_codec(const AVCodec* decoder, AVHWDeviceType hardware_type,
                            AVPixelFormat pixel_format) {
        if (codec != nullptr) {
            avcodec_free_context(&codec);
        }
        hardware_decode = false;
        hardware_pixel_format = AV_PIX_FMT_NONE;
        hardware_device.clear();

        AVCodecContext* candidate = avcodec_alloc_context3(decoder);
        if (candidate == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to allocate video decoder context");
        }
        int result = avcodec_parameters_to_context(candidate, stream->codecpar);
        if (result < 0) {
            avcodec_free_context(&candidate);
            return av_status(base::ErrorCode::kInternal,
                             "failed to copy video codec parameters", result);
        }
        candidate->pkt_timebase = stream->time_base;

        if (hardware_type != AV_HWDEVICE_TYPE_NONE) {
            AVBufferRef* device = nullptr;
            result = av_hwdevice_ctx_create(&device, hardware_type, nullptr, nullptr, 0);
            if (result < 0) {
                avcodec_free_context(&candidate);
                if (device != nullptr) {
                    av_buffer_unref(&device);
                }
                return av_status(base::ErrorCode::kNotSupported,
                                 "failed to create hardware decode device", result);
            }
            candidate->hw_device_ctx = av_buffer_ref(device);
            av_buffer_unref(&device);
            if (candidate->hw_device_ctx == nullptr) {
                avcodec_free_context(&candidate);
                return base::Status::error(base::ErrorCode::kInternal,
                                           "failed to reference hardware decode device");
            }
            hardware_pixel_format = pixel_format;
            candidate->opaque = this;
            candidate->get_format = &Impl::select_hardware_format;
        }

        result = avcodec_open2(candidate, decoder, nullptr);
        if (result < 0) {
            hardware_pixel_format = AV_PIX_FMT_NONE;
            avcodec_free_context(&candidate);
            return av_status(base::ErrorCode::kNotSupported,
                             hardware_type == AV_HWDEVICE_TYPE_NONE
                                 ? "failed to open video decoder"
                                 : "failed to open hardware video decoder",
                             result);
        }
        codec = candidate;
        if (hardware_type != AV_HWDEVICE_TYPE_NONE) {
            hardware_decode = true;
            const char* device_name = av_hwdevice_get_type_name(hardware_type);
            if (device_name != nullptr) {
                hardware_device = device_name;
            }
        }
        return base::Status::success();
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
        bool opened = false;
        if (decode_options.prefer_hardware) {
            for (const HardwareDecodeCandidate& candidate :
                 hardware_decode_candidates(decoder)) {
                const base::Status hardware_status =
                    open_codec(decoder, candidate.device_type, candidate.pixel_format);
                if (hardware_status.ok()) {
                    opened = true;
                    break;
                }
            }
        }
        if (!opened) {
            const base::Status software_status =
                open_codec(decoder, AV_HWDEVICE_TYPE_NONE, AV_PIX_FMT_NONE);
            if (!software_status.ok()) {
                return software_status;
            }
        }

        packet = av_packet_alloc();
        frame = av_frame_alloc();
        converted_frame = av_frame_alloc();
        if (packet == nullptr || frame == nullptr || converted_frame == nullptr) {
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
        info.hardware_decode = hardware_decode;
        info.hardware_device = hardware_device;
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
            av_frame_unref(converted_frame);
            active_frame = nullptr;
            int result = avcodec_receive_frame(codec, frame);
            if (result == 0) {
                if (frame->hw_frames_ctx != nullptr) {
                    result = av_hwframe_transfer_data(converted_frame, frame, 0);
                    if (result < 0) {
                        return av_status(base::ErrorCode::kIoError,
                                         "failed to download hardware decoded frame", result);
                    }
                    converted_frame->best_effort_timestamp = frame->best_effort_timestamp;
                    converted_frame->pts = frame->pts;
                    converted_frame->pkt_dts = frame->pkt_dts;
                    active_frame = converted_frame;
                } else {
                    active_frame = frame;
                }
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
        const AVFrame* input = active_frame != nullptr ? active_frame : frame;
        if (input->width <= 0 || input->height <= 0 || input->format < 0) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "decoded frame has invalid format");
        }
        const AVPixelFormat source_format = static_cast<AVPixelFormat>(input->format);
        if (sws == nullptr || sws_source_width != input->width ||
            sws_source_height != input->height || sws_source_format != source_format) {
            if (sws != nullptr) {
                sws_freeContext(sws);
                sws = nullptr;
            }
            sws = sws_getContext(input->width, input->height, source_format, output_width,
                                 output_height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr,
                                 nullptr);
            if (sws == nullptr) {
                return base::Status::error(
                    base::ErrorCode::kNotSupported,
                    "failed to create FFmpeg RGBA conversion context");
            }
            sws_source_width = input->width;
            sws_source_height = input->height;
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
        const int scaled = sws_scale(sws, input->data, input->linesize, 0, input->height,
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
        const AVFrame* current = active_frame != nullptr ? active_frame : frame;
        int64_t timestamp = current->best_effort_timestamp;
        if (timestamp == AV_NOPTS_VALUE) {
            timestamp = current->pts;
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

    base::Status seek_locked(FrameNumber frame) {
        const AVRational frame_duration{static_cast<int>(info.frame_rate.den),
                                        static_cast<int>(info.frame_rate.num)};
        const std::int64_t timestamp =
            av_rescale_q(frame, frame_duration, stream->time_base);
        int result = av_seek_frame(format, stream_index, timestamp, AVSEEK_FLAG_BACKWARD);
        if (result < 0) {
            return av_status(base::ErrorCode::kOutOfRange, "failed to seek video", result);
        }
        avcodec_flush_buffers(codec);
        draining = false;
        pending.reset();
        active_frame = nullptr;
        next_frame = frame;

        while (true) {
            auto decoded = decode_raw_frame();
            if (!decoded.ok()) {
                return decoded.status();
            }
            if (!decoded.value()) {
                return base::Status::errorf(base::ErrorCode::kOutOfRange,
                                            "cannot seek to frame {}: end of stream", frame);
            }
            const FrameNumber current = source_frame_number();
            if (current < frame) {
                continue;
            }
            if (current > frame) {
                return base::Status::errorf(base::ErrorCode::kOutOfRange,
                                            "seek to frame {} overshot to frame {}",
                                            frame, current);
            }
            auto data = convert_frame(frame);
            if (!data.ok()) {
                return data.status();
            }
            pending = std::move(data).value();
            next_frame = frame + 1;
            return base::Status::success();
        }
    }

    base::Status switch_to_software(FrameNumber target) {
        const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
        if (decoder == nullptr) {
            return base::Status::error(
                base::ErrorCode::kNotSupported,
                "software decoder is unavailable after hardware decode failure");
        }
        const base::Status opened =
            open_codec(decoder, AV_HWDEVICE_TYPE_NONE, AV_PIX_FMT_NONE);
        if (!opened.ok()) {
            return opened;
        }
        info.hardware_decode = false;
        info.hardware_device.clear();
        return seek_locked(target);
    }
};

FFmpegVideoDecoder::FFmpegVideoDecoder() : impl_(std::make_unique<Impl>()) {}
FFmpegVideoDecoder::~FFmpegVideoDecoder() = default;

base::Status FFmpegVideoDecoder::open(const std::filesystem::path& path,
                                      const VideoDecodeOptions& options) {
    impl_->close();
    return impl_->open_input(path, options);
}

bool FFmpegVideoDecoder::is_open() const noexcept {
    return impl_ != nullptr && impl_->open;
}

const VideoStreamInfo& FFmpegVideoDecoder::info() const noexcept {
    static const VideoStreamInfo empty{};
    return impl_ != nullptr ? impl_->info : empty;
}

base::Result<std::optional<FrameData>> FFmpegVideoDecoder::decode_next() {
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
        if (impl_->hardware_decode) {
            const base::Status fallback = impl_->switch_to_software(impl_->next_frame);
            if (fallback.ok()) {
                return decode_next();
            }
        }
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

base::Status FFmpegVideoDecoder::seek(FrameNumber frame) {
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
    const base::Status status = impl_->seek_locked(frame);
    if (!status.ok() && impl_->hardware_decode &&
        status.code() != base::ErrorCode::kOutOfRange) {
        return impl_->switch_to_software(frame);
    }
    return status;
}

void FFmpegVideoDecoder::close() noexcept {
    if (impl_ != nullptr) {
        impl_->close();
    }
}

}  // namespace rookie::nle
