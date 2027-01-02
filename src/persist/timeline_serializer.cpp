#include "persist/timeline_serializer.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <string>

#include "algorithm/algorithm_registry.h"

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
            track.keys.push_back(Keyframe{time, value, static_cast<InterpType>(interp)});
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
        !reader.string(media.path) || !reader.u64(media.file_size) || !reader.i64(media.mtime_ns) ||
        !reader.u64(media.hash_prefix) || !reader.u32(stream) || !reader.u32(width) ||
        !reader.u32(height) || !reader.u32(format) || !reader.u32(sample_rate) ||
        format > static_cast<std::uint32_t>(PixelFormat::Float32) ||
        !reader.boolean(media.offline)) {
        return false;
    }
    media.stream_index = static_cast<std::int32_t>(stream);
    media.resolution = {static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
    media.pixel_format = static_cast<PixelFormat>(format);
    media.sample_rate = static_cast<std::int32_t>(sample_rate);
    return true;
}

void write_effect(Writer& writer, const Effect& effect) {
    writer.u64(effect.id.hi);
    writer.u64(effect.id.lo);
    writer.string(effect.type_id.empty() ? effect_type_id(effect.type) : effect.type_id);
    writer.u32(effect.type_version);
    write_range(writer, effect.active_range);
    write_param_set(writer, effect.params);
    writer.boolean(effect.enabled);
    writer.string(effect.node_group_id);
}

bool read_effect(Reader& reader, Effect& effect, bool has_v4, bool has_v5) {
    if (!reader.u64(effect.id.hi) || !reader.u64(effect.id.lo)) {
        return false;
    }
    if (has_v5) {
        if (!reader.string(effect.type_id) || !reader.u32(effect.type_version)) {
            return false;
        }
        const auto mapped = effect_type_from_id(effect.type_id);
        effect.type = mapped.has_value() ? *mapped : EffectType::Custom;
    } else {
        std::uint32_t type = 0;
        if (!reader.u32(type) || type > static_cast<std::uint32_t>(EffectType::Starlight)) {
            return false;
        }
        effect.type = static_cast<EffectType>(type);
        effect.type_id = effect_type_id(effect.type);
        effect.type_version = 1;
    }
    if (!read_range(reader, effect.active_range) || !read_param_set(reader, effect.params)) {
        return false;
    }
    if (has_v4) {
        if (!reader.boolean(effect.enabled) || !reader.string(effect.node_group_id)) {
            return false;
        }
    }
    return true;
}

void write_optional_uuid_field(Writer& writer, const std::optional<UUID128>& id) {
    write_optional_uuid(writer, id);
}

bool read_optional_uuid_field(Reader& reader, std::optional<UUID128>& id) {
    return read_optional_uuid(reader, id);
}

void write_graph_socket(Writer& writer, const GraphSocket& socket) {
    writer.string(socket.name);
    writer.u32(static_cast<std::uint32_t>(socket.type));
    writer.boolean(socket.is_field);
}

bool read_graph_socket(Reader& reader, GraphSocket& socket) {
    std::uint32_t type = 0;
    if (!reader.string(socket.name) || !reader.u32(type) ||
        type > static_cast<std::uint32_t>(SocketType::Field) || !reader.boolean(socket.is_field)) {
        return false;
    }
    socket.type = static_cast<SocketType>(type);
    return true;
}

void write_param_value_optional(Writer& writer, const std::optional<ParamValue>& value) {
    if (value.has_value()) {
        writer.u8(1);
        write_param_value(writer, *value);
    } else {
        writer.u8(0);
    }
}

bool read_param_value_optional(Reader& reader, std::optional<ParamValue>& value) {
    std::uint8_t present = 0;
    if (!reader.u8(present) || present > 1) {
        return false;
    }
    if (present == 0) {
        value.reset();
        return true;
    }
    ParamValue parsed;
    if (!read_param_value(reader, parsed)) {
        return false;
    }
    value = std::move(parsed);
    return true;
}

void write_graph_node(Writer& writer, const GraphNode& node) {
    writer.u64(node.id.hi);
    writer.u64(node.id.lo);
    writer.string(node.type);
    writer.string(node.name);
    writer.f32(node.x);
    writer.f32(node.y);
    writer.u32(static_cast<std::uint32_t>(node.inputs.size()));
    for (const GraphSocket& socket : node.inputs) {
        write_graph_socket(writer, socket);
    }
    writer.u32(static_cast<std::uint32_t>(node.outputs.size()));
    for (const GraphSocket& socket : node.outputs) {
        write_graph_socket(writer, socket);
    }
    writer.u32(static_cast<std::uint32_t>(node.params.size()));
    for (const GraphParam& param : node.params) {
        writer.string(param.id);
        writer.string(param.label);
        writer.string(param.mode);
        write_param_value_optional(writer, param.value);
        write_optional_uuid_field(writer, param.field_node);
        writer.i64(param.field_socket);
        writer.u8(param.domain.has_value() ? 1 : 0);
        if (param.domain.has_value()) {
            writer.u32(static_cast<std::uint32_t>(*param.domain));
        }
        writer.boolean(param.accepts_field);
    }
    writer.string(node.cache_state);
    writer.string(node.error);
    writer.boolean(node.is_frame);
    writer.boolean(node.is_reroute);
    writer.boolean(node.is_switch);
    writer.boolean(node.is_compare);
    writer.boolean(node.is_boolean);
}

bool read_graph_node(Reader& reader, GraphNode& node) {
    std::uint32_t count = 0;
    if (!reader.u64(node.id.hi) || !reader.u64(node.id.lo) || !reader.string(node.type) ||
        !reader.string(node.name) || !reader.f32(node.x) || !reader.f32(node.y) ||
        !reader.count(count)) {
        return false;
    }
    node.inputs.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        GraphSocket socket;
        if (!read_graph_socket(reader, socket)) {
            return false;
        }
        node.inputs.push_back(std::move(socket));
    }
    if (!reader.count(count)) {
        return false;
    }
    node.outputs.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        GraphSocket socket;
        if (!read_graph_socket(reader, socket)) {
            return false;
        }
        node.outputs.push_back(std::move(socket));
    }
    if (!reader.count(count)) {
        return false;
    }
    node.params.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        GraphParam param;
        std::uint8_t has_domain = 0;
        std::uint32_t domain = 0;
        std::int64_t field_socket = -1;
        if (!reader.string(param.id) || !reader.string(param.label) || !reader.string(param.mode) ||
            !read_param_value_optional(reader, param.value) ||
            !read_optional_uuid_field(reader, param.field_node) || !reader.i64(field_socket) ||
            !reader.u8(has_domain) || has_domain > 1) {
            return false;
        }
        param.field_socket = static_cast<int>(field_socket);
        if (has_domain == 1) {
            if (!reader.u32(domain) || domain > static_cast<std::uint32_t>(FieldDomain::Event)) {
                return false;
            }
            param.domain = static_cast<FieldDomain>(domain);
        }
        if (!reader.boolean(param.accepts_field)) {
            return false;
        }
        node.params.push_back(std::move(param));
    }
    if (!reader.string(node.cache_state) || !reader.string(node.error) ||
        !reader.boolean(node.is_frame) || !reader.boolean(node.is_reroute) ||
        !reader.boolean(node.is_switch) || !reader.boolean(node.is_compare) ||
        !reader.boolean(node.is_boolean)) {
        return false;
    }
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
            writer.string(clip.source_type_id);
            write_param_set(writer, clip.source_params);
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
                writer.string(transition.type_id.empty() ? transition_type_id(transition.kind)
                                                         : transition.type_id);
                writer.u32(transition.type_version);
                writer.i64(transition.duration);
                write_param_set(writer, transition.params);
            }
            writer.string(clip.variant);
            writer.u32(clip.color_rgb);
        }
    }
    writer.u32(static_cast<std::uint32_t>(timeline.folders.size()));
    for (const Folder& folder : timeline.folders) {
        writer.u64(folder.id.hi);
        writer.u64(folder.id.lo);
        writer.string(folder.name);
        writer.string(folder.icon);
        writer.boolean(folder.expanded);
        write_optional_uuid_field(writer, folder.parent_id);
        writer.u32(static_cast<std::uint32_t>(folder.children.size()));
        for (const FolderId& child : folder.children) {
            writer.u64(child.hi);
            writer.u64(child.lo);
        }
        writer.u32(static_cast<std::uint32_t>(folder.tracks.size()));
        for (const TrackId& track : folder.tracks) {
            writer.u64(track.hi);
            writer.u64(track.lo);
        }
        writer.u32(static_cast<std::uint32_t>(folder.props.size()));
        for (const auto& [key, value] : folder.props) {
            writer.string(key);
            writer.string(value);
        }
    }
    writer.u32(static_cast<std::uint32_t>(timeline.node_groups.size()));
    for (const NodeGroup& group : timeline.node_groups) {
        writer.u64(group.id.hi);
        writer.u64(group.id.lo);
        writer.string(group.name);
        writer.string(group.asset_id);
        writer.u32(static_cast<std::uint32_t>(group.nodes.size()));
        for (const GraphNode& node : group.nodes) {
            write_graph_node(writer, node);
        }
        writer.u32(static_cast<std::uint32_t>(group.links.size()));
        for (const GraphLink& link : group.links) {
            writer.u64(link.from_node.hi);
            writer.u64(link.from_node.lo);
            writer.i64(link.from_socket);
            writer.u64(link.to_node.hi);
            writer.u64(link.to_node.lo);
            writer.i64(link.to_socket);
            writer.u32(static_cast<std::uint32_t>(link.type));
        }
    }
    writer.u32(static_cast<std::uint32_t>(timeline.ui_state.size()));
    for (const auto& [key, value] : timeline.ui_state) {
        writer.string(key);
        writer.string(value);
    }
}

bool read_timeline_payload(Reader& reader, Timeline& timeline, std::uint32_t schema_version) {
    const bool has_metadata = schema_version >= 2;
    const bool has_hierarchy = schema_version >= 3;
    const bool has_v4 = schema_version >= 4;
    const bool has_v5 = schema_version >= 5;
    if (!reader.u64(timeline.id.hi) || !reader.u64(timeline.id.lo)) {
        return false;
    }
    if (has_metadata) {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t sample_rate = 0;
        if (!reader.string(timeline.project_name) ||
            !read_rational(reader, timeline.project_frame_rate) || !reader.u32(width) ||
            !reader.u32(height) || !reader.u32(sample_rate) || !reader.u64(timeline.version)) {
            return false;
        }
        timeline.resolution = {static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)};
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
            kind > static_cast<std::uint32_t>(TrackKind::Algorithm) || !reader.i64(layer) ||
            !reader.boolean(track.enabled) ||
            (has_metadata && (!reader.boolean(track.locked) || !reader.boolean(track.muted) ||
                              !reader.boolean(track.solo))) ||
            !reader.string(track.name)) {
            return false;
        }
        track.kind = static_cast<TrackKind>(kind);
        track.layer = static_cast<int>(layer);
        if (has_hierarchy) {
            std::uint32_t link_state = 0;
            std::uint32_t effect_count = 0;
            if (!read_optional_uuid(reader, track.parent_id) || !reader.u32(link_state) ||
                link_state > static_cast<std::uint32_t>(TrackLinkState::Detached) ||
                !read_optional_uuid(reader, track.linked_track_id) || !reader.count(effect_count)) {
                return false;
            }
            track.link_state = static_cast<TrackLinkState>(link_state);
            track.effects.reserve(effect_count);
            for (std::uint32_t effect_index = 0; effect_index < effect_count; ++effect_index) {
                Effect effect;
                if (!read_effect(reader, effect, has_v4, has_v5)) {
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
            if (has_v5) {
                if (!reader.string(clip.source_type_id) ||
                    !read_param_set(reader, clip.source_params)) {
                    return false;
                }
            } else if (source_kind == 1) {
                clip.source_type_id = "rookie.clip.nested_timeline";
            }
            if (!read_rational(reader, clip.source_frame_rate) ||
                !read_range(reader, clip.source_range) ||
                !read_range(reader, clip.timeline_range) || !read_rational(reader, clip.speed) ||
                !reader.boolean(clip.flags.offline) || !reader.boolean(clip.flags.locked) ||
                !reader.boolean(clip.flags.baked)) {
                return false;
            }
            std::uint32_t effect_count = 0;
            if (!reader.count(effect_count)) {
                return false;
            }
            clip.effects.reserve(effect_count);
            for (std::uint32_t effect_index = 0; effect_index < effect_count; ++effect_index) {
                Effect effect;
                if (!read_effect(reader, effect, has_v4, has_v5)) {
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
                if (!reader.u64(transition.id.hi) || !reader.u64(transition.id.lo) ||
                    !reader.u32(boundary) || boundary > static_cast<std::uint32_t>(Boundary::Out)) {
                    return false;
                }
                transition.boundary = static_cast<Boundary>(boundary);
                if (has_v5) {
                    if (!reader.string(transition.type_id) ||
                        !reader.u32(transition.type_version)) {
                        return false;
                    }
                    const auto mapped = transition_kind_from_id(transition.type_id);
                    transition.kind = mapped.has_value() ? *mapped : TransKind::Custom;
                } else {
                    std::uint32_t transition_kind = 0;
                    if (!reader.u32(transition_kind) ||
                        transition_kind > static_cast<std::uint32_t>(TransKind::Custom)) {
                        return false;
                    }
                    transition.kind = static_cast<TransKind>(transition_kind);
                    transition.type_id = transition_type_id(transition.kind);
                    transition.type_version = 1;
                }
                if (!reader.i64(transition.duration) ||
                    !read_param_set(reader, transition.params)) {
                    return false;
                }
                clip.transitions.push_back(std::move(transition));
            }
            if (has_v4) {
                if (!reader.string(clip.variant) || !reader.u32(clip.color_rgb)) {
                    return false;
                }
            }
            track.clips.push_back(std::move(clip));
        }
        timeline.tracks.push_back(std::move(track));
    }
    if (has_v4) {
        std::uint32_t count = 0;
        if (!reader.count(count)) {
            return false;
        }
        timeline.folders.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            Folder folder;
            if (!reader.u64(folder.id.hi) || !reader.u64(folder.id.lo) ||
                !reader.string(folder.name) || !reader.string(folder.icon) ||
                !reader.boolean(folder.expanded) ||
                !read_optional_uuid_field(reader, folder.parent_id)) {
                return false;
            }
            std::uint32_t ref_count = 0;
            if (!reader.count(ref_count)) {
                return false;
            }
            folder.children.reserve(ref_count);
            for (std::uint32_t child_index = 0; child_index < ref_count; ++child_index) {
                FolderId child;
                if (!reader.u64(child.hi) || !reader.u64(child.lo)) {
                    return false;
                }
                folder.children.push_back(child);
            }
            if (!reader.count(ref_count)) {
                return false;
            }
            folder.tracks.reserve(ref_count);
            for (std::uint32_t track_index = 0; track_index < ref_count; ++track_index) {
                TrackId track_id;
                if (!reader.u64(track_id.hi) || !reader.u64(track_id.lo)) {
                    return false;
                }
                folder.tracks.push_back(track_id);
            }
            if (!reader.count(ref_count)) {
                return false;
            }
            for (std::uint32_t prop_index = 0; prop_index < ref_count; ++prop_index) {
                std::string key;
                std::string value;
                if (!reader.string(key) || !reader.string(value)) {
                    return false;
                }
                folder.props[std::move(key)] = std::move(value);
            }
            timeline.folders.push_back(std::move(folder));
        }
        if (!reader.count(count)) {
            return false;
        }
        timeline.node_groups.reserve(count);
        for (std::uint32_t group_index = 0; group_index < count; ++group_index) {
            NodeGroup group;
            if (!reader.u64(group.id.hi) || !reader.u64(group.id.lo) ||
                !reader.string(group.name) || !reader.string(group.asset_id)) {
                return false;
            }
            std::uint32_t node_count = 0;
            std::uint32_t link_count = 0;
            if (!reader.count(node_count)) {
                return false;
            }
            group.nodes.reserve(node_count);
            for (std::uint32_t node_index = 0; node_index < node_count; ++node_index) {
                GraphNode node;
                if (!read_graph_node(reader, node)) {
                    return false;
                }
                group.nodes.push_back(std::move(node));
            }
            if (!reader.count(link_count)) {
                return false;
            }
            group.links.reserve(link_count);
            for (std::uint32_t link_index = 0; link_index < link_count; ++link_index) {
                GraphLink link;
                std::int64_t from_socket = 0;
                std::int64_t to_socket = 0;
                std::uint32_t type = 0;
                if (!reader.u64(link.from_node.hi) || !reader.u64(link.from_node.lo) ||
                    !reader.i64(from_socket) || !reader.u64(link.to_node.hi) ||
                    !reader.u64(link.to_node.lo) || !reader.i64(to_socket) || !reader.u32(type) ||
                    type > static_cast<std::uint32_t>(SocketType::Field)) {
                    return false;
                }
                link.from_socket = static_cast<int>(from_socket);
                link.to_socket = static_cast<int>(to_socket);
                link.type = static_cast<SocketType>(type);
                group.links.push_back(link);
            }
            timeline.node_groups.push_back(std::move(group));
        }
        if (!reader.count(count)) {
            return false;
        }
        for (std::uint32_t index = 0; index < count; ++index) {
            std::string key;
            std::string value;
            if (!reader.string(key) || !reader.string(value)) {
                return false;
            }
            timeline.ui_state[std::move(key)] = std::move(value);
        }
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
        return base::Status::errorf(base::ErrorCode::kNotSupported,
                                    "timeline schema version {} is newer than supported version {}",
                                    version, kCurrentTimelineSchemaVersion);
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
        } else if (version >= 1 && version <= 4) {
            read_version = version;
        } else {
            return base::Status::errorf(base::ErrorCode::kNotImplemented,
                                        "timeline schema version {} requires migration to {}",
                                        version, kCurrentTimelineSchemaVersion);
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
