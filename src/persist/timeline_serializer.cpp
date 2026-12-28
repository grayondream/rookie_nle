#include "persist/timeline_serializer.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <string>

namespace rookie::nle {
namespace {

constexpr std::uint32_t kMaxStringBytes = 1U << 20;
constexpr std::uint32_t kMaxCollectionItems = 1U << 20;

class Writer {
public:
    void u8(std::uint8_t value) {
        bytes_.push_back(value);
    }
    void u32(std::uint32_t value) {
        for (int index = 0; index < 4; ++index) {
            bytes_.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
        }
    }
    void u64(std::uint64_t value) {
        for (int index = 0; index < 8; ++index) {
            bytes_.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
        }
    }
    void i64(std::int64_t value) {
        u64(static_cast<std::uint64_t>(value));
    }
    void f32(float value) {
        u32(std::bit_cast<std::uint32_t>(value));
    }
    void boolean(bool value) {
        u8(value ? 1U : 0U);
    }
    void string(const std::string& value) {
        u32(static_cast<std::uint32_t>(value.size()));
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }
    void raw(const std::vector<std::uint8_t>& value) {
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }

    [[nodiscard]] std::vector<std::uint8_t> finish() {
        return std::move(bytes_);
    }

private:
    std::vector<std::uint8_t> bytes_{};
};

class Reader {
public:
    explicit Reader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    bool u8(std::uint8_t& value) {
        if (!ensure(1)) {
            return false;
        }
        value = bytes_[position_++];
        return true;
    }
    bool u32(std::uint32_t& value) {
        if (!ensure(4)) {
            return false;
        }
        value = 0;
        for (int index = 0; index < 4; ++index) {
            value |= static_cast<std::uint32_t>(bytes_[position_++]) << (index * 8);
        }
        return true;
    }
    bool u64(std::uint64_t& value) {
        if (!ensure(8)) {
            return false;
        }
        value = 0;
        for (int index = 0; index < 8; ++index) {
            value |= static_cast<std::uint64_t>(bytes_[position_++]) << (index * 8);
        }
        return true;
    }
    bool i64(std::int64_t& value) {
        std::uint64_t raw = 0;
        if (!u64(raw)) {
            return false;
        }
        value = static_cast<std::int64_t>(raw);
        return true;
    }
    bool f32(float& value) {
        std::uint32_t bits = 0;
        if (!u32(bits)) {
            return false;
        }
        value = std::bit_cast<float>(bits);
        return true;
    }
    bool boolean(bool& value) {
        std::uint8_t raw = 0;
        if (!u8(raw) || raw > 1) {
            return false;
        }
        value = raw == 1;
        return true;
    }
    bool string(std::string& value) {
        std::uint32_t size = 0;
        if (!u32(size) || size > kMaxStringBytes || !ensure(size)) {
            return false;
        }
        value.assign(bytes_.begin() + static_cast<std::ptrdiff_t>(position_),
                     bytes_.begin() + static_cast<std::ptrdiff_t>(position_ + size));
        position_ += size;
        return true;
    }
    bool count(std::uint32_t& value) {
        return u32(value) && value <= kMaxCollectionItems;
    }
    [[nodiscard]] bool ok() const noexcept {
        return ok_;
    }
    [[nodiscard]] bool at_end() const noexcept {
        return position_ == bytes_.size();
    }

private:
    bool ensure(std::size_t size) {
        if (!ok_ || size > bytes_.size() - position_) {
            ok_ = false;
            return false;
        }
        return true;
    }

    std::span<const std::uint8_t> bytes_;
    std::size_t position_{0};
    bool ok_{true};
};

void write_rational(Writer& writer, const Rational& rational) {
    writer.i64(rational.num);
    writer.i64(rational.den);
}

bool read_rational(Reader& reader, Rational& rational) {
    std::int64_t num = 0;
    std::int64_t den = 0;
    if (!reader.i64(num) || !reader.i64(den)) {
        return false;
    }
    rational = Rational{num, den};
    return true;
}

void write_range(Writer& writer, const FrameRange& range) {
    writer.i64(range.start);
    writer.i64(range.duration);
}

bool read_range(Reader& reader, FrameRange& range) {
    std::int64_t start = 0;
    std::int64_t duration = 0;
    if (!reader.i64(start) || !reader.i64(duration)) {
        return false;
    }
    range = FrameRange{start, duration};
    return true;
}

void write_optional_uuid(Writer& writer, const std::optional<UUID128>& id) {
    if (id.has_value()) {
        writer.u8(1);
        writer.u64(id->hi);
        writer.u64(id->lo);
    } else {
        writer.u8(0);
    }
}

bool read_optional_uuid(Reader& reader, std::optional<UUID128>& id) {
    std::uint8_t present = 0;
    if (!reader.u8(present) || present > 1) {
        return false;
    }
    if (present == 0) {
        id.reset();
        return true;
    }
    UUID128 value;
    if (!reader.u64(value.hi) || !reader.u64(value.lo)) {
        return false;
    }
    id = value;
    return true;
}

void write_param_value(Writer& writer, const ParamValue& value) {
    writer.u8(static_cast<std::uint8_t>(value.index()));
    std::visit(
        [&writer](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, std::int64_t>) {
                writer.i64(item);
            } else if constexpr (std::is_same_v<T, float>) {
                writer.f32(item);
            } else if constexpr (std::is_same_v<T, bool>) {
                writer.boolean(item);
            } else {
                writer.string(item);
            }
        },
        value);
}

bool read_param_value(Reader& reader, ParamValue& value) {
    std::uint8_t index = 0;
    if (!reader.u8(index)) {
        return false;
    }
    switch (index) {
        case 0: {
            std::int64_t item = 0;
            if (!reader.i64(item)) {
                return false;
            }
            value = item;
            return true;
        }
        case 1: {
            float item = 0.0F;
            if (!reader.f32(item)) {
                return false;
            }
            value = item;
            return true;
        }
        case 2: {
            bool item = false;
            if (!reader.boolean(item)) {
                return false;
            }
            value = item;
            return true;
        }
        case 3: {
            std::string item;
            if (!reader.string(item)) {
                return false;
            }
            value = std::move(item);
            return true;
        }
        default:
            return false;
    }
}

void write_param_set(Writer& writer, const ParamSet& params) {
    writer.u32(static_cast<std::uint32_t>(params.constants.size()));
    for (const auto& [name, value] : params.constants) {
        writer.string(name);
        write_param_value(writer, value);
    }
    writer.u32(static_cast<std::uint32_t>(params.tracks.size()));
    for (const auto& [name, track] : params.tracks) {
        writer.string(name);
        writer.u32(static_cast<std::uint32_t>(track.keys.size()));
        for (const Keyframe& key : track.keys) {
            writer.i64(key.time);
            writer.f32(key.value);
            writer.u32(static_cast<std::uint32_t>(key.interp));
        }
    }
}

bool read_param_set(Reader& reader, ParamSet& params) {
    std::uint32_t count = 0;
    if (!reader.count(count)) {
        return false;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        std::string name;
        ParamValue value;
        if (!reader.string(name) || !read_param_value(reader, value)) {
            return false;
        }
        params.constants[std::move(name)] = std::move(value);
    }
    if (!reader.count(count)) {
        return false;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        std::string name;
        std::uint32_t key_count = 0;
        if (!reader.string(name) || !reader.count(key_count)) {
            return false;
        }
        KeyframeTrack track;
        track.keys.reserve(key_count);
        for (std::uint32_t key_index = 0; key_index < key_count; ++key_index) {
            std::int64_t time = 0;
            float value = 0.0F;
            std::uint32_t interp = 0;
            if (!reader.i64(time) || !reader.f32(value) || !reader.u32(interp) ||
                interp > static_cast<std::uint32_t>(InterpType::Bezier)) {
                return false;
            }
            track.keys.push_back(
                Keyframe{time, value, static_cast<InterpType>(interp)});
        }
        params.tracks[std::move(name)] = std::move(track);
    }
    return true;
}

void write_reason(Writer& writer, const Timeline& timeline) {
    writer.u64(timeline.id.hi);
    writer.u64(timeline.id.lo);
    writer.string(timeline.project_name);
    write_rational(writer, timeline.project_frame_rate);
    writer.u32(static_cast<std::uint32_t>(timeline.resolution.width));
    writer.u32(static_cast<std::uint32_t>(timeline.resolution.height));
    writer.u32(static_cast<std::uint32_t>(timeline.audio_sample_rate));
    writer.u64(timeline.version);
}

void write_media(Writer& writer, const MediaRef& media) {
    writer.u64(media.media_id.hi);
    writer.u64(media.media_id.lo);
    writer.string(media.path);

    writer.u64(media.file_size);
    writer.i64(media.mtime_ns);
    writer.u64(media.hash_prefix);
    writer.u32(static_cast<std::uint32_t>(media.stream_index));
    writer.u32(static_cast<std::uint32_t>(media.resolution.width));
    writer.u32(static_cast<std::uint32_t>(media.resolution.height));
    writer.u32(static_cast<std::uint32_t>(media.pixel_format));
    writer.u32(static_cast<std::uint32_t>(media.sample_rate));
    writer.boolean(media.offline);
}

bool read_media(Reader& reader, MediaRef& media, bool has_media_id) {
    std::uint32_t stream = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t format = 0;
    std::uint32_t sample_rate = 0;
    if ((has_media_id && (!reader.u64(media.media_id.hi) || !reader.u64(media.media_id.lo))) ||
        !reader.string(media.path) || !reader.u64(media.file_size) ||
        !reader.i64(media.mtime_ns) || !reader.u64(media.hash_prefix) ||
        !reader.u32(stream) || !reader.u32(width) || !reader.u32(height) ||
        !reader.u32(format) || !reader.u32(sample_rate) ||
        format > static_cast<std::uint32_t>(PixelFormat::Float32) ||
        !reader.boolean(media.offline)) {
        return false;
    }
    media.stream_index = static_cast<std::int32_t>(stream);
    media.resolution = {static_cast<std::int32_t>(width),
                        static_cast<std::int32_t>(height)};
    media.pixel_format = static_cast<PixelFormat>(format);
    media.sample_rate = static_cast<std::int32_t>(sample_rate);
    return true;
}

void write_effect(Writer& writer, const Effect& effect) {
    writer.u64(effect.id.hi);
    writer.u64(effect.id.lo);
    writer.u32(static_cast<std::uint32_t>(effect.type));
    write_range(writer, effect.active_range);
    write_param_set(writer, effect.params);
}

bool read_effect(Reader& reader, Effect& effect) {
    std::uint32_t type = 0;
    if (!reader.u64(effect.id.hi) || !reader.u64(effect.id.lo) ||
        !reader.u32(type) || type > static_cast<std::uint32_t>(EffectType::Starlight) ||
        !read_range(reader, effect.active_range) ||
        !read_param_set(reader, effect.params)) {
        return false;
    }
    effect.type = static_cast<EffectType>(type);
    return true;
}

void write_timeline_payload(Writer& writer, const Timeline& timeline) {
    write_reason(writer, timeline);
    writer.u32(static_cast<std::uint32_t>(timeline.tracks.size()));
    for (const Track& track : timeline.tracks) {
        writer.u64(track.id.hi);
        writer.u64(track.id.lo);
        writer.u32(static_cast<std::uint32_t>(track.kind));
        writer.i64(track.layer);
        writer.boolean(track.enabled);
        writer.boolean(track.locked);
        writer.boolean(track.muted);
        writer.boolean(track.solo);
        writer.string(track.name);
        write_optional_uuid(writer, track.parent_id);
        writer.u32(static_cast<std::uint32_t>(track.link_state));
        write_optional_uuid(writer, track.linked_track_id);
        writer.u32(static_cast<std::uint32_t>(track.effects.size()));
        for (const Effect& effect : track.effects) {
            write_effect(writer, effect);
        }
        writer.u32(static_cast<std::uint32_t>(track.clips.size()));
        for (const Clip& clip : track.clips) {
            writer.u64(clip.id.hi);
            writer.u64(clip.id.lo);
            writer.string(clip.name);
            if (const MediaRef* media = clip.media_source()) {
                writer.u8(0);
                write_media(writer, *media);
            } else {
                writer.u8(1);
                const NestedTimeline* nested = clip.nested_source();
                const UUID128 inner = nested != nullptr ? nested->inner : UUID128{};
                writer.u64(inner.hi);
                writer.u64(inner.lo);
            }
            write_rational(writer, clip.source_frame_rate);
            write_range(writer, clip.source_range);
            write_range(writer, clip.timeline_range);
            write_rational(writer, clip.speed);
            writer.boolean(clip.flags.offline);
            writer.boolean(clip.flags.locked);
            writer.boolean(clip.flags.baked);
            writer.u32(static_cast<std::uint32_t>(clip.effects.size()));
            for (const Effect& effect : clip.effects) {
                write_effect(writer, effect);
            }
            writer.u32(static_cast<std::uint32_t>(clip.transitions.size()));
            for (const Transition& transition : clip.transitions) {
                writer.u64(transition.id.hi);
                writer.u64(transition.id.lo);
                writer.u32(static_cast<std::uint32_t>(transition.boundary));
                writer.u32(static_cast<std::uint32_t>(transition.kind));
                writer.i64(transition.duration);
                write_param_set(writer, transition.params);
            }
        }
    }
}

bool read_timeline_payload(Reader& reader, Timeline& timeline,
                           std::uint32_t schema_version) {
    const bool has_metadata = schema_version >= 2;
    const bool has_hierarchy = schema_version >= 3;
    if (!reader.u64(timeline.id.hi) || !reader.u64(timeline.id.lo)) {
        return false;
    }
    if (has_metadata) {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t sample_rate = 0;
        if (!reader.string(timeline.project_name) ||
            !read_rational(reader, timeline.project_frame_rate) ||
            !reader.u32(width) || !reader.u32(height) ||
            !reader.u32(sample_rate) || !reader.u64(timeline.version)) {
            return false;
        }
        timeline.resolution = {static_cast<std::int32_t>(width),
                               static_cast<std::int32_t>(height)};
        timeline.audio_sample_rate = static_cast<int>(sample_rate);
    } else if (!read_rational(reader, timeline.project_frame_rate) ||
               !reader.u64(timeline.version)) {
        return false;
    }
    std::uint32_t track_count = 0;
    if (!reader.count(track_count)) {
        return false;
    }
    timeline.tracks.reserve(track_count);
    for (std::uint32_t track_index = 0; track_index < track_count; ++track_index) {
        Track track;
        std::uint32_t kind = 0;
        std::uint32_t clip_count = 0;
        std::int64_t layer = 0;
        if (!reader.u64(track.id.hi) || !reader.u64(track.id.lo) || !reader.u32(kind) ||
            kind > static_cast<std::uint32_t>(TrackKind::Algorithm) ||
            !reader.i64(layer) || !reader.boolean(track.enabled) ||
            (has_metadata && (!reader.boolean(track.locked) ||
                              !reader.boolean(track.muted) || !reader.boolean(track.solo))) ||
            !reader.string(track.name)) {
            return false;
        }
        track.kind = static_cast<TrackKind>(kind);
        track.layer = static_cast<int>(layer);
        if (has_hierarchy) {
            std::uint32_t link_state = 0;
            std::uint32_t effect_count = 0;
            if (!read_optional_uuid(reader, track.parent_id) ||
                !reader.u32(link_state) ||
                link_state > static_cast<std::uint32_t>(TrackLinkState::Detached) ||
                !read_optional_uuid(reader, track.linked_track_id) ||
                !reader.count(effect_count)) {
                return false;
            }
            track.link_state = static_cast<TrackLinkState>(link_state);
            track.effects.reserve(effect_count);
            for (std::uint32_t effect_index = 0; effect_index < effect_count;
                 ++effect_index) {
                Effect effect;
                if (!read_effect(reader, effect)) {
                    return false;
                }
                track.effects.push_back(std::move(effect));
            }
        }
        if (!reader.count(clip_count)) {
            return false;
        }
        track.clips.reserve(clip_count);
        for (std::uint32_t clip_index = 0; clip_index < clip_count; ++clip_index) {
            Clip clip;
            std::uint8_t source_kind = 0;
            if (!reader.u64(clip.id.hi) || !reader.u64(clip.id.lo) ||
                (has_metadata && !reader.string(clip.name)) || !reader.u8(source_kind)) {
                return false;
            }
            if (source_kind == 0) {
                MediaRef media;
                if (!read_media(reader, media, has_metadata)) {
                    return false;
                }
                clip.source = std::move(media);
            } else if (source_kind == 1) {
                NestedTimeline nested;
                if (!reader.u64(nested.inner.hi) || !reader.u64(nested.inner.lo)) {
                    return false;
                }
                clip.source = nested;
            } else {
                return false;
            }
            if (!read_rational(reader, clip.source_frame_rate) ||
                !read_range(reader, clip.source_range) ||
                !read_range(reader, clip.timeline_range) ||
                !read_rational(reader, clip.speed) || !reader.boolean(clip.flags.offline) ||
                !reader.boolean(clip.flags.locked) || !reader.boolean(clip.flags.baked)) {
                return false;
            }
            std::uint32_t effect_count = 0;
            if (!reader.count(effect_count)) {
                return false;
            }
            clip.effects.reserve(effect_count);
            for (std::uint32_t effect_index = 0; effect_index < effect_count;
                 ++effect_index) {
                Effect effect;
                if (!read_effect(reader, effect)) {
                    return false;
                }
                clip.effects.push_back(std::move(effect));
            }
            std::uint32_t transition_count = 0;
            if (!reader.count(transition_count)) {
                return false;
            }
            clip.transitions.reserve(transition_count);
            for (std::uint32_t transition_index = 0; transition_index < transition_count;
                 ++transition_index) {
                Transition transition;
                std::uint32_t boundary = 0;
                std::uint32_t transition_kind = 0;
                if (!reader.u64(transition.id.hi) || !reader.u64(transition.id.lo) ||
                    !reader.u32(boundary) || boundary > static_cast<std::uint32_t>(Boundary::Out) ||
                    !reader.u32(transition_kind) ||
                    transition_kind > static_cast<std::uint32_t>(TransKind::Custom) ||
                    !reader.i64(transition.duration) ||
                    !read_param_set(reader, transition.params)) {
                    return false;
                }
                transition.boundary = static_cast<Boundary>(boundary);
                transition.kind = static_cast<TransKind>(transition_kind);
                clip.transitions.push_back(std::move(transition));
            }
            track.clips.push_back(std::move(clip));
        }
        timeline.tracks.push_back(std::move(track));
    }
    return reader.ok();
}

}  // namespace

base::Result<std::vector<std::uint8_t>> serialize_timeline(const Timeline& timeline) {
    Writer payload_writer;
    write_timeline_payload(payload_writer, timeline);
    const std::vector<std::uint8_t> payload = payload_writer.finish();

    Writer writer;
    writer.u8('R');
    writer.u8('N');
    writer.u8('L');
    writer.u8('E');
    writer.u32(static_cast<std::uint32_t>(payload.size()));
    writer.u32(static_cast<std::uint32_t>(kCurrentTimelineSchemaVersion));
    writer.raw(payload);
    return writer.finish();
}

base::Result<Timeline> deserialize_timeline(std::span<const std::uint8_t> bytes,
                                            const MigrationChain* migrations) {
    if (bytes.size() < 12) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "timeline payload is too short");
    }
    if (bytes[0] != 'R' || bytes[1] != 'N' || bytes[2] != 'L' || bytes[3] != 'E') {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "timeline payload magic mismatch");
    }
    Reader header(bytes.subspan(4, 8));
    std::uint32_t payload_size = 0;
    std::uint32_t version = 0;
    if (!header.u32(payload_size) || !header.u32(version)) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "timeline payload header is invalid");
    }
    if (payload_size != bytes.size() - 12) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "timeline payload size mismatch");
    }
    if (version > static_cast<std::uint32_t>(kCurrentTimelineSchemaVersion)) {
        return base::Status::errorf(
            base::ErrorCode::kNotSupported,
            "timeline schema version {} is newer than supported version {}", version,
            kCurrentTimelineSchemaVersion);
    }
    std::vector<std::uint8_t> payload(bytes.begin() + 12, bytes.end());
    std::uint32_t read_version = version;
    if (version < static_cast<std::uint32_t>(kCurrentTimelineSchemaVersion)) {
        if (migrations != nullptr) {
            auto migrated = migrations->migrate(static_cast<int>(version), std::move(payload));
            if (!migrated.ok()) {
                return migrated.status();
            }
            payload = std::move(migrated).value();
            read_version = static_cast<std::uint32_t>(kCurrentTimelineSchemaVersion);
        } else if (version == 1 || version == 2) {
            read_version = version;
        } else {
            return base::Status::errorf(
                base::ErrorCode::kNotImplemented,
                "timeline schema version {} requires migration to {}", version,
                kCurrentTimelineSchemaVersion);
        }
    }

    Reader reader(payload);
    Timeline timeline;
    if (!read_timeline_payload(reader, timeline, read_version) || !reader.at_end()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "timeline payload is corrupted");
    }
    const base::Status validation = timeline.validate();
    if (!validation.ok()) {
        return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                    "timeline payload is invalid: {}", validation.message());
    }
    return timeline;
}

}  // namespace rookie::nle
