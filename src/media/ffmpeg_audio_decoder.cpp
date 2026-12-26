#include "media/ffmpeg_audio_decoder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libswresample/swresample.h>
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

struct FFmpegAudioDecoder::Impl {
    AVFormatContext* format{nullptr};
    AVCodecContext* codec{nullptr};
    AVStream* stream{nullptr};
    AVPacket* packet{nullptr};
    AVFrame* frame{nullptr};
    SwrContext* swr{nullptr};
    AVChannelLayout output_layout{};
    bool output_layout_initialized{false};
    int stream_index{-1};
    int output_sample_rate{48000};
    int output_channels{2};
    bool open{false};
    bool input_eof{false};
    bool flush_sent{false};
    bool decoder_eof{false};
    bool resampler_drained{false};
    bool output_position_initialized{false};
    std::int64_t next_output_sample{0};
    std::int64_t seek_target{-1};
    std::optional<AudioPcmChunk> pending{};
    AudioStreamInfo info{};
    AudioDecodeOptions options{};

    ~Impl() {
        close();
    }

    void close() noexcept {
        if (swr != nullptr) {
            swr_free(&swr);
            swr = nullptr;
        }
        if (output_layout_initialized) {
            av_channel_layout_uninit(&output_layout);
            output_layout = {};
            output_layout_initialized = false;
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
        output_sample_rate = 48000;
        output_channels = 2;
        open = false;
        input_eof = false;
        flush_sent = false;
        decoder_eof = false;
        resampler_drained = false;
        output_position_initialized = false;
        next_output_sample = 0;
        seek_target = -1;
        pending.reset();
        info = {};
        options = {};
    }

    base::Status open_input(const std::filesystem::path& path,
                            const AudioDecodeOptions& decode_options) {
        options = decode_options;
        if (path.empty()) {
            return base::Status::error(base::ErrorCode::kInvalidArgument, "audio path is empty");
        }
        std::error_code file_error;
        if (!std::filesystem::exists(path, file_error) || file_error) {
            return base::Status::errorf(base::ErrorCode::kNotFound,
                                        "audio file does not exist: {}", path.string());
        }
        if (decode_options.target_sample_rate <= 0) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "target sample rate must be positive");
        }
        if (decode_options.target_channels <= 0) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "target channel count must be positive");
        }
        if (decode_options.stream_index < -1) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "stream index must be -1 or non-negative");
        }

        const std::string filename = path.string();
        int result = avformat_open_input(&format, filename.c_str(), nullptr, nullptr);
        if (result < 0) {
            return av_status(base::ErrorCode::kIoError, "failed to open audio input", result);
        }
        result = avformat_find_stream_info(format, nullptr);
        if (result < 0) {
            return av_status(base::ErrorCode::kIoError, "failed to read audio stream info",
                             result);
        }

        if (decode_options.stream_index >= 0) {
            if (decode_options.stream_index >= static_cast<int>(format->nb_streams)) {
                return base::Status::errorf(base::ErrorCode::kNotFound,
                                            "stream index {} out of range",
                                            decode_options.stream_index);
            }
            stream_index = decode_options.stream_index;
            stream = format->streams[stream_index];
            if (stream->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) {
                return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                            "stream {} is not an audio stream", stream_index);
            }
        } else {
            result = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
            if (result < 0) {
                return av_status(base::ErrorCode::kNotFound, "no audio stream found", result);
            }
            stream_index = result;
            stream = format->streams[stream_index];
        }

        const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
        if (decoder == nullptr) {
            return base::Status::errorf(
                base::ErrorCode::kNotSupported,
                "no FFmpeg audio decoder available for codec '{}'",
                avcodec_get_name(stream->codecpar->codec_id));
        }
        codec = avcodec_alloc_context3(decoder);
        if (codec == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to allocate audio decoder context");
        }
        result = avcodec_parameters_to_context(codec, stream->codecpar);
        if (result < 0) {
            return av_status(base::ErrorCode::kInternal,
                             "failed to copy audio codec parameters", result);
        }
        codec->pkt_timebase = stream->time_base;
        result = avcodec_open2(codec, decoder, nullptr);
        if (result < 0) {
            return av_status(base::ErrorCode::kNotSupported,
                             "failed to open audio decoder", result);
        }

        packet = av_packet_alloc();
        frame = av_frame_alloc();
        if (packet == nullptr || frame == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "failed to allocate FFmpeg audio decode buffers");
        }

        output_sample_rate = decode_options.target_sample_rate;
        output_channels = decode_options.target_channels;
        av_channel_layout_default(&output_layout, output_channels);
        output_layout_initialized = true;

        AVChannelLayout input_layout{};
        bool input_layout_initialized = false;
        if (codec->ch_layout.nb_channels > 0) {
            result = av_channel_layout_copy(&input_layout, &codec->ch_layout);
        } else {
            av_channel_layout_default(&input_layout, 1);
            result = 0;
        }
        if (result < 0) {
            return av_status(base::ErrorCode::kInternal,
                             "failed to copy audio channel layout", result);
        }
        input_layout_initialized = true;

        if (codec->sample_fmt == AV_SAMPLE_FMT_NONE || codec->sample_rate <= 0) {
            av_channel_layout_uninit(&input_layout);
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "audio stream has invalid sample format");
        }

        result = swr_alloc_set_opts2(&swr, &output_layout, AV_SAMPLE_FMT_FLT,
                                     output_sample_rate, &input_layout, codec->sample_fmt,
                                     codec->sample_rate, 0, nullptr);
        if (input_layout_initialized) {
            av_channel_layout_uninit(&input_layout);
        }
        if (result < 0 || swr == nullptr) {
            return av_status(base::ErrorCode::kInternal,
                             "failed to configure audio resampler", result);
        }
        result = swr_init(swr);
        if (result < 0) {
            return av_status(base::ErrorCode::kInternal,
                             "failed to initialize audio resampler", result);
        }

        info.stream_index = stream_index;
        info.codec_name = avcodec_get_name(stream->codecpar->codec_id);
        info.sample_rate = codec->sample_rate > 0 ? codec->sample_rate
                                                  : stream->codecpar->sample_rate;
        info.channels = codec->ch_layout.nb_channels > 0
                            ? codec->ch_layout.nb_channels
                            : stream->codecpar->ch_layout.nb_channels;
        if (format->duration != AV_NOPTS_VALUE && format->duration >= 0) {
            info.duration_ms =
                av_rescale_q(format->duration, AV_TIME_BASE_Q, AVRational{1, 1000});
        } else if (stream->duration != AV_NOPTS_VALUE && stream->duration >= 0) {
            info.duration_ms =
                av_rescale_q(stream->duration, stream->time_base, AVRational{1, 1000});
        }
        open = true;
        return base::Status::success();
    }

    std::int64_t frame_start_sample(const AVFrame* current) const {
        std::int64_t timestamp = current->best_effort_timestamp;
        if (timestamp == AV_NOPTS_VALUE) {
            timestamp = current->pts;
        }
        if (timestamp == AV_NOPTS_VALUE || !stream->time_base.num || !stream->time_base.den) {
            return next_output_sample;
        }
        if (stream->start_time != AV_NOPTS_VALUE) {
            timestamp -= stream->start_time;
        }
        const double seconds = static_cast<double>(timestamp) * av_q2d(stream->time_base);
        const std::int64_t sample =
            static_cast<std::int64_t>(std::llround(seconds * output_sample_rate));
        return std::max<std::int64_t>(0, sample);
    }

    base::Result<std::vector<float>> convert_frame(const AVFrame* source, bool draining) {
        const int max_frames =
            draining ? std::max(256, swr_get_out_samples(swr, 0) + 64)
                     : std::max(1, swr_get_out_samples(swr, source->nb_samples));
        if (max_frames <= 0) {
            return std::vector<float>{};
        }
        std::vector<float> output(static_cast<std::size_t>(max_frames) *
                                  static_cast<std::size_t>(output_channels));
        std::uint8_t* output_data[1] = {
            static_cast<std::uint8_t*>(static_cast<void*>(output.data()))};
        int converted = 0;
        if (draining) {
            converted = swr_convert(swr, output_data, max_frames, nullptr, 0);
        } else {
            const std::uint8_t* input_data[AV_NUM_DATA_POINTERS] = {};
            for (int index = 0; index < AV_NUM_DATA_POINTERS; ++index) {
                input_data[index] = source->extended_data[index];
            }
            converted = swr_convert(swr, output_data, max_frames, input_data,
                                    source->nb_samples);
        }
        if (converted < 0) {
            return av_status(base::ErrorCode::kInternal,
                             "failed to convert decoded audio to PCM", converted);
        }
        output.resize(static_cast<std::size_t>(converted) *
                      static_cast<std::size_t>(output_channels));
        return output;
    }

    base::Result<std::optional<AudioPcmChunk>> decode_one_chunk() {
        while (true) {
            if (decoder_eof) {
                if (resampler_drained) {
                    return std::optional<AudioPcmChunk>{};
                }
                resampler_drained = true;
                auto drained = convert_frame(nullptr, true);
                if (!drained.ok()) {
                    return drained.status();
                }
                if (drained.value().empty()) {
                    return std::optional<AudioPcmChunk>{};
                }
                AudioPcmChunk chunk;
                chunk.sample_rate = output_sample_rate;
                chunk.channels = output_channels;
                chunk.start_sample = next_output_sample;
                const std::size_t frames =
                    drained.value().size() / static_cast<std::size_t>(output_channels);
                next_output_sample += static_cast<std::int64_t>(frames);
                chunk.samples = std::move(drained).value();
                return std::optional<AudioPcmChunk>{std::move(chunk)};
            }

            av_frame_unref(frame);
            int result = avcodec_receive_frame(codec, frame);
            if (result == AVERROR(EAGAIN)) {
                if (input_eof) {
                    if (!flush_sent) {
                        flush_sent = true;
                        result = avcodec_send_packet(codec, nullptr);
                        if (result < 0 && result != AVERROR_EOF &&
                            result != AVERROR(EAGAIN)) {
                            return av_status(base::ErrorCode::kIoError,
                                             "failed to flush audio decoder", result);
                        }
                    } else {
                        decoder_eof = true;
                    }
                    continue;
                }
                while (true) {
                    result = av_read_frame(format, packet);
                    if (result == AVERROR_EOF) {
                        input_eof = true;
                        flush_sent = true;
                        result = avcodec_send_packet(codec, nullptr);
                        if (result < 0 && result != AVERROR_EOF &&
                            result != AVERROR(EAGAIN)) {
                            return av_status(base::ErrorCode::kIoError,
                                             "failed to flush audio decoder", result);
                        }
                        break;
                    }
                    if (result < 0) {
                        return av_status(base::ErrorCode::kIoError,
                                         "failed to read audio packet", result);
                    }
                    if (packet->stream_index != stream_index) {
                        av_packet_unref(packet);
                        continue;
                    }
                    result = avcodec_send_packet(codec, packet);
                    av_packet_unref(packet);
                    if (result < 0 && result != AVERROR_EOF &&
                        result != AVERROR(EAGAIN)) {
                        return av_status(base::ErrorCode::kIoError,
                                         "failed to submit audio packet", result);
                    }
                    break;
                }
                continue;
            }
            if (result == AVERROR_EOF) {
                decoder_eof = true;
                continue;
            }
            if (result < 0) {
                return av_status(base::ErrorCode::kIoError,
                                 "failed to decode audio frame", result);
            }

            const std::int64_t frame_position = frame_start_sample(frame);
            auto converted = convert_frame(frame, false);
            if (!converted.ok()) {
                return converted.status();
            }
            const std::size_t frames =
                converted.value().size() / static_cast<std::size_t>(output_channels);
            if (frames == 0) {
                continue;
            }
            if (!output_position_initialized) {
                next_output_sample = frame_position;
                output_position_initialized = true;
            }
            AudioPcmChunk chunk;
            chunk.sample_rate = output_sample_rate;
            chunk.channels = output_channels;
            chunk.start_sample = next_output_sample;
            chunk.samples = std::move(converted).value();
            next_output_sample += static_cast<std::int64_t>(frames);
            return std::optional<AudioPcmChunk>{std::move(chunk)};
        }
    }
};

FFmpegAudioDecoder::FFmpegAudioDecoder() : impl_(std::make_unique<Impl>()) {}
FFmpegAudioDecoder::~FFmpegAudioDecoder() = default;

base::Status FFmpegAudioDecoder::open(const std::filesystem::path& path,
                                      const AudioDecodeOptions& options) {
    impl_->close();
    return impl_->open_input(path, options);
}

bool FFmpegAudioDecoder::is_open() const noexcept {
    return impl_ != nullptr && impl_->open;
}

const AudioStreamInfo& FFmpegAudioDecoder::info() const noexcept {
    static const AudioStreamInfo empty{};
    return impl_ != nullptr ? impl_->info : empty;
}

base::Result<std::optional<AudioPcmChunk>> FFmpegAudioDecoder::decode_next() {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio decoder is not open");
    }
    if (impl_->pending.has_value()) {
        AudioPcmChunk chunk = std::move(*impl_->pending);
        impl_->pending.reset();
        return std::optional<AudioPcmChunk>{std::move(chunk)};
    }
    while (true) {
        auto decoded = impl_->decode_one_chunk();
        if (!decoded.ok()) {
            return decoded.status();
        }
        if (!decoded.value().has_value()) {
            return std::optional<AudioPcmChunk>{};
        }
        AudioPcmChunk chunk = std::move(*decoded.value());
        const std::int64_t frames = static_cast<std::int64_t>(
            chunk.samples.size() / static_cast<std::size_t>(chunk.channels));
        if (impl_->seek_target >= 0) {
            const std::int64_t chunk_end = chunk.start_sample + frames;
            if (chunk_end <= impl_->seek_target) {
                continue;
            }
            if (chunk.start_sample < impl_->seek_target) {
                const std::int64_t skip = impl_->seek_target - chunk.start_sample;
                const std::size_t skip_samples =
                    static_cast<std::size_t>(skip) * static_cast<std::size_t>(chunk.channels);
                if (skip_samples >= chunk.samples.size()) {
                    continue;
                }
                chunk.samples.erase(
                    chunk.samples.begin(),
                    chunk.samples.begin() + static_cast<std::ptrdiff_t>(skip_samples));
                chunk.start_sample = impl_->seek_target;
            }
            impl_->seek_target = -1;
        }
        return std::optional<AudioPcmChunk>{std::move(chunk)};
    }
}

base::Status FFmpegAudioDecoder::seek_sample(std::int64_t sample) {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio decoder is not open");
    }
    if (sample < 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio seek sample is negative");
    }
    const std::int64_t timestamp = av_rescale_q_rnd(
        sample, AVRational{1, impl_->output_sample_rate}, impl_->stream->time_base,
        AV_ROUND_DOWN);
    const int result =
        av_seek_frame(impl_->format, impl_->stream_index, timestamp, AVSEEK_FLAG_BACKWARD);
    if (result < 0) {
        return av_status(base::ErrorCode::kOutOfRange, "failed to seek audio", result);
    }
    avcodec_flush_buffers(impl_->codec);
    swr_close(impl_->swr);
    const int resampler_result = swr_init(impl_->swr);
    if (resampler_result < 0) {
        return av_status(base::ErrorCode::kInternal,
                         "failed to reset audio resampler", resampler_result);
    }
    impl_->input_eof = false;
    impl_->flush_sent = false;
    impl_->decoder_eof = false;
    impl_->resampler_drained = false;
    impl_->output_position_initialized = false;
    impl_->next_output_sample = sample;
    impl_->seek_target = sample;
    impl_->pending.reset();
    return base::Status::success();
}

void FFmpegAudioDecoder::close() noexcept {
    if (impl_ != nullptr) {
        impl_->close();
    }
}

}  // namespace rookie::nle
