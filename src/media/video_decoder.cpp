#include "media/video_decoder.h"

#include <cstdint>
#include <limits>
#include <map>
#include <utility>

#include "media/video_codec_backend.h"

namespace rookie::nle {
namespace {

constexpr std::size_t kFrameCacheCapacity = 32;

}  // namespace

struct VideoDecoder::Cache {
    struct Entry {
        FrameData data{};
        std::uint64_t last_used{0};
    };

    const FrameData* find(FrameNumber frame) {
        const auto iterator = entries.find(frame);
        if (iterator == entries.end()) {
            return nullptr;
        }
        iterator->second.last_used = ++tick;
        return &iterator->second.data;
    }

    void insert(const FrameData& data) {
        const FrameNumber frame = data.source_frame;
        const auto existing = entries.find(frame);
        if (existing != entries.end()) {
            existing->second.data = data;
            existing->second.last_used = ++tick;
            return;
        }
        entries.emplace(frame, Entry{data, ++tick});
        evict_to_capacity();
    }

    void evict_to_capacity() {
        while (entries.size() > kFrameCacheCapacity) {
            auto victim = entries.end();
            std::uint64_t oldest_tick = std::numeric_limits<std::uint64_t>::max();
            for (auto iterator = entries.begin(); iterator != entries.end(); ++iterator) {
                if (iterator->second.last_used <= oldest_tick) {
                    oldest_tick = iterator->second.last_used;
                    victim = iterator;
                }
            }
            if (victim == entries.end()) {
                break;
            }
            entries.erase(victim);
        }
    }

    void clear() {
        entries.clear();
        tick = 0;
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return entries.size();
    }

    std::map<FrameNumber, Entry> entries{};
    std::uint64_t tick{0};
};

VideoDecoder::VideoDecoder() : cache_(std::make_unique<Cache>()) {}
VideoDecoder::~VideoDecoder() = default;
VideoDecoder::VideoDecoder(VideoDecoder&&) noexcept = default;
VideoDecoder& VideoDecoder::operator=(VideoDecoder&&) noexcept = default;
VideoDecoder::VideoDecoder(std::unique_ptr<VideoDecoderBackend> backend)
    : backend_(std::move(backend)), cache_(std::make_unique<Cache>()) {}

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
    auto decoded = backend_->decode_next();
    if (!decoded.ok()) {
        return decoded.status();
    }
    if (!decoded.value().has_value()) {
        return std::optional<FrameData>{};
    }
    FrameData data = std::move(*decoded.value());
    next_frame_ = data.source_frame + 1;
    positioned_ = true;
    cache_->insert(data);
    return std::optional<FrameData>{std::move(data)};
}

base::Result<FrameData> VideoDecoder::decode_frame(FrameNumber frame) {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video decoder is not open");
    }
    if (frame < 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "decode frame cannot be negative");
    }
    if (info().frame_count > 0 && frame >= info().frame_count) {
        return base::Status::errorf(base::ErrorCode::kOutOfRange,
                                    "decode frame {} is out of range", frame);
    }
    if (const FrameData* cached = cache_->find(frame)) {
        return *cached;
    }
    if ((!positioned_ && frame > 0) || (positioned_ && frame < next_frame_)) {
        const base::Status status = seek(frame);
        if (!status.ok()) {
            return status;
        }
    }
    while (next_frame_ <= frame) {
        auto decoded = decode_next();
        if (!decoded.ok()) {
            return decoded.status();
        }
        if (!decoded.value().has_value()) {
            return base::Status::errorf(base::ErrorCode::kOutOfRange,
                                        "cannot decode frame {}: end of stream", frame);
        }
        const FrameNumber decoded_frame = decoded.value()->source_frame;
        if (decoded_frame == frame) {
            return std::move(*decoded.value());
        }
        if (decoded_frame > frame) {
            return base::Status::errorf(base::ErrorCode::kOutOfRange,
                                        "decode frame {} overshot to frame {}", frame,
                                        decoded_frame);
        }
    }
    return base::Status::errorf(base::ErrorCode::kInternal, "failed to decode frame {}", frame);
}

base::Status VideoDecoder::seek(FrameNumber frame) {
    if (!is_open()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "video decoder is not open");
    }
    cache_->clear();
    const base::Status status = backend_->seek(frame);
    if (status.ok()) {
        next_frame_ = frame;
        positioned_ = true;
    } else {
        positioned_ = false;
    }
    return status;
}

std::size_t VideoDecoder::cached_frame_count() const noexcept {
    return cache_ != nullptr ? cache_->size() : 0U;
}

void VideoDecoder::close() noexcept {
    if (backend_ != nullptr) {
        backend_->close();
    }
    if (cache_ != nullptr) {
        cache_->clear();
    }
    next_frame_ = 0;
    positioned_ = false;
}

}  // namespace rookie::nle
