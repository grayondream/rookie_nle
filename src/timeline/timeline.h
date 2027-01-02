#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "core/clip_flags.h"
#include "error/status.h"
#include "timeline/effect.h"
#include "timeline/media.h"

namespace rookie::nle {

struct Clip {
    ClipId id{};
    std::string name{};
    ClipSource source{MediaRef{}};
    std::string source_type_id{"rookie.clip.media"};
    ParamSet source_params{};
    Rational source_frame_rate{30, 1};
    FrameRange source_range{0, 0};
    FrameRange timeline_range{0, 0};
    Rational speed{1, 1};
    std::vector<Effect> effects{};
    std::vector<Transition> transitions{};
    ClipFlags flags{};
    std::string variant{"v1"};
    std::uint32_t color_rgb{0};

    [[nodiscard]] const MediaRef* media_source() const {
        return std::get_if<MediaRef>(&source);
    }

    [[nodiscard]] const NestedTimeline* nested_source() const {
        return std::get_if<NestedTimeline>(&source);
    }

    [[nodiscard]] bool is_nested() const {
        return nested_source() != nullptr;
    }

    bool operator==(const Clip&) const noexcept = default;
};

struct Track {
    TrackId id{};
    TrackKind kind{TrackKind::Video};
    int layer{0};
    std::optional<TrackId> parent_id{};
    TrackLinkState link_state{TrackLinkState::None};
    std::optional<TrackId> linked_track_id{};
    std::vector<Clip> clips{};
    std::vector<Effect> effects{};
    bool enabled{true};
    bool locked{false};
    bool muted{false};
    bool solo{false};
    std::string name{};

    bool operator==(const Track&) const noexcept = default;
};

struct Folder {
    FolderId id{};
    std::string name{};
    std::string icon{"folder"};
    bool expanded{true};
    std::optional<FolderId> parent_id{};
    std::vector<FolderId> children{};
    std::vector<TrackId> tracks{};
    std::map<std::string, std::string> props{};

    bool operator==(const Folder&) const noexcept = default;
};

struct GraphSocket {
    std::string name{};
    SocketType type{SocketType::Media};
    bool is_field{false};

    bool operator==(const GraphSocket&) const noexcept = default;
};

struct GraphParam {
    std::string id{};
    std::string label{};
    std::string mode{"constant"};
    std::optional<ParamValue> value{};
    std::optional<NodeId> field_node{};
    int field_socket{-1};
    std::optional<FieldDomain> domain{};
    bool accepts_field{false};

    bool operator==(const GraphParam&) const noexcept = default;
};

struct GraphNode {
    NodeId id{};
    std::string type{};
    std::string name{};
    float x{0.0F};
    float y{0.0F};
    std::vector<GraphSocket> inputs{};
    std::vector<GraphSocket> outputs{};
    std::vector<GraphParam> params{};
    std::string cache_state{"cached"};
    std::string error{};
    bool is_frame{false};
    bool is_reroute{false};
    bool is_switch{false};
    bool is_compare{false};
    bool is_boolean{false};

    bool operator==(const GraphNode&) const noexcept = default;
};

struct GraphLink {
    NodeId from_node{};
    int from_socket{0};
    NodeId to_node{};
    int to_socket{0};
    SocketType type{SocketType::Media};

    bool operator==(const GraphLink&) const noexcept = default;
};

struct NodeGroup {
    NodeGroupId id{};
    std::string name{};
    std::string asset_id{};
    std::vector<GraphNode> nodes{};
    std::vector<GraphLink> links{};

    bool operator==(const NodeGroup&) const noexcept = default;
};

struct Timeline {
    TimelineId id{};
    std::string project_name{};
    Rational project_frame_rate{30, 1};
    Resolution resolution{1920, 1080};
    int audio_sample_rate{48000};
    std::vector<Track> tracks{};
    TimelineVersion version{0};
    std::vector<Folder> folders{};
    std::vector<NodeGroup> node_groups{};
    std::map<std::string, std::string> ui_state{};

    [[nodiscard]] Track* find_track(const TrackId& id);
    [[nodiscard]] const Track* find_track(const TrackId& id) const;
    [[nodiscard]] Clip* find_clip(const ClipId& id);
    [[nodiscard]] const Clip* find_clip(const ClipId& id) const;
    [[nodiscard]] Track* find_track_of_clip(const ClipId& id);
    [[nodiscard]] const Track* find_track_of_clip(const ClipId& id) const;
    [[nodiscard]] Folder* find_folder(const FolderId& id);
    [[nodiscard]] const Folder* find_folder(const FolderId& id) const;
    [[nodiscard]] NodeGroup* find_node_group(const NodeGroupId& id);
    [[nodiscard]] const NodeGroup* find_node_group(const NodeGroupId& id) const;
    [[nodiscard]] const Folder* folder_of_track(const TrackId& id) const;
    [[nodiscard]] FrameNumber duration() const;
    [[nodiscard]] std::vector<const Track*> track_children(const TrackId& id) const;
    [[nodiscard]] FrameRange track_content_range(const Track& track) const;
    [[nodiscard]] base::Status validate() const;

    base::Status add_track(Track track);
    base::Status remove_track(const TrackId& id);
    base::Status add_clip(const TrackId& track_id, Clip clip);
    base::Status remove_clip(const ClipId& id);
    base::Status validate_clip(const Clip& clip) const;

    [[nodiscard]] std::shared_ptr<Timeline> clone() const {
        return std::make_shared<Timeline>(*this);
    }

    bool operator==(const Timeline&) const noexcept = default;
};

}  // namespace rookie::nle
