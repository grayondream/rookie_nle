#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "core/clip_flags.h"
#include "core/codec_value.h"
#include "core/effect_value.h"
#include "core/frame.h"
#include "core/frame_data.h"
#include "core/media_value.h"
#include "core/uuid.h"
#include "error/result.h"
#include "error/status.h"

namespace rookie::nle {

using ProjectId = UUID128;
using MediaId = UUID128;
using JobId = UUID128;

struct ProjectSettings {
    std::string name{};
    Rational frame_rate{30, 1};
    Resolution resolution{1920, 1080};
    int audio_sample_rate{48000};
};

struct ProjectSnapshot {
    ProjectId id{};
    std::string name{};
    ProjectSettings settings{};
    bool dirty{false};
    bool can_undo{false};
    bool can_redo{false};
    std::string undo_label{};
    std::string redo_label{};
};

struct TimelineSelection {
    std::vector<TrackId> tracks{};
    std::vector<ClipId> clips{};
    std::vector<EffectId> effects{};
    std::vector<TransitionId> transitions{};
    std::optional<FolderId> folder{};
    std::optional<ModifierId> modifier{};
    std::optional<NodeId> node{};
};

struct SessionState {
    TimelineId active_timeline{};
    TimelineVersion timeline_version{0};
    FrameNumber playhead{0};
    TimelineSelection selection{};
    bool playing{false};
    bool playing_preview{false};
};

struct MediaClipSource {
    MediaId media_id{};
};

struct NestedClipSource {
    TimelineId timeline_id{};
};

using ClipSourceSnapshot = std::variant<MediaClipSource, NestedClipSource>;

struct KeyframeSnapshot {
    FrameNumber frame{0};
    float value{0.0F};
    InterpType interp{InterpType::Linear};
};

struct ParamSetSnapshot {
    std::map<std::string, ParamValue> constants{};
    std::map<std::string, std::vector<KeyframeSnapshot>> tracks{};
};

struct EffectSnapshot {
    EffectId id{};
    EffectType type{EffectType::Custom};
    std::string type_id{};
    std::uint32_t type_version{1};
    std::string display_name{};
    FrameRange active_range{};
    ParamSetSnapshot params{};
    bool enabled{true};
    std::string node_group_id{};
};

enum class ModifierCacheState {
    Cached,
    Invalid,
    Computing,
    Error,
};

struct ModifierSnapshot {
    ModifierId id{};
    ClipId clip_id{};
    std::string name{};
    std::string node_group_id{};
    std::string type{};
    bool enabled{true};
    ModifierCacheState cache_state{ModifierCacheState::Cached};
    FrameRange active_range{};
    ParamSetSnapshot params{};
};

struct TransitionSnapshot {
    TransitionId id{};
    Boundary boundary{Boundary::Out};
    TransKind kind{TransKind::CrossDissolve};
    std::string type_id{};
    std::uint32_t type_version{1};
    FrameNumber duration{0};
    ParamSetSnapshot params{};
};

struct ClipSnapshot {
    ClipId id{};
    TrackId track_id{};
    std::string name{};
    ClipSourceSnapshot source{};
    std::string source_type_id{};
    ParamSetSnapshot source_params{};
    FrameRange timeline_range{};
    FrameRange source_range{};
    Rational speed{1, 1};
    ClipFlags flags{};
    std::vector<EffectSnapshot> effects{};
    std::vector<TransitionSnapshot> transitions{};
    std::string variant{"v1"};
    std::uint32_t color_rgb{0};
    bool is_composite{false};
    std::vector<ModifierSnapshot> modifiers{};
};

struct TrackSnapshot {
    TrackId id{};
    TrackKind kind{TrackKind::Video};
    int index{0};
    int layer{0};
    std::string name{};
    bool enabled{true};
    bool locked{false};
    bool muted{false};
    bool solo{false};
    std::vector<ClipSnapshot> clips{};
    std::optional<TrackId> parent_id{};
    TrackLinkState link_state{TrackLinkState::None};
    std::optional<TrackId> linked_track_id{};
    std::vector<EffectSnapshot> effects{};
    std::vector<TrackSnapshot> children{};
};

struct FolderSnapshot {
    FolderId id{};
    std::string name{};
    std::string icon{};
    bool expanded{true};
    FolderId parent_id{};
    std::map<std::string, std::string> props{};
    std::vector<TrackId> track_ids{};
    std::vector<FolderSnapshot> children{};
};

struct TimelineSnapshot {
    TimelineId id{};
    TimelineVersion version{0};
    Rational frame_rate{30, 1};
    FrameNumber duration{0};
    std::vector<TrackSnapshot> tracks{};
    std::vector<FolderSnapshot> folders{};
    std::map<std::string, std::string> ui_state{};
};

struct PipelinePortSnapshot {
    int index{0};
    std::string name{};
    std::string data_type{};
    std::string format{};
    Resolution resolution{};
    Rational frame_rate{};
    bool connected{false};
    std::string connected_node{};
    int connected_port{0};
};

struct PipelineNodeSnapshot {
    std::string id{};
    std::string kind{};
    std::string label{};
    std::string detail{};
    std::string lane{};
    std::string domain{};
    std::string work_kind{};
    std::uint64_t required_caps{0};
    std::string cache_key{};
    bool range_analysis{false};
    bool stateful{false};
    std::vector<std::string> resources{};
    std::vector<PipelinePortSnapshot> inputs{};
    std::vector<PipelinePortSnapshot> outputs{};
};

struct PipelineEdgeSnapshot {
    std::string from{};
    std::string to{};
    int from_port{0};
    int to_port{0};
    std::string data_type{};
};

struct PipelineSnapshot {
    TimelineVersion timeline_version{0};
    FrameNumber frame{0};
    bool preview{false};
    bool audio_driven{false};
    std::vector<PipelineNodeSnapshot> nodes{};
    std::vector<PipelineEdgeSnapshot> edges{};
};

struct LayoutQuery {
    std::optional<FrameRange> visible_range{};
    bool include_hidden_tracks{false};
};

struct TransitionLayoutSpan {
    TransitionId transition_id{};
    FrameRange timeline_range{};
    bool active{false};
};

struct ClipLayoutSpan {
    ClipId clip_id{};
    FrameRange timeline_range{};
    FrameRange effective_range{};
    FrameRange trim_min_range{};
    FrameRange trim_max_range{};
    std::vector<TransitionLayoutSpan> transitions{};
};

struct TrackLayoutRow {
    TrackId track_id{};
    int index{0};
    std::vector<ClipLayoutSpan> clips{};
    std::optional<TrackId> parent_track_id{};
    int depth{0};
    TrackKind kind{TrackKind::Video};
    std::string name{};
    TrackLinkState link_state{TrackLinkState::None};
    std::optional<TrackId> linked_track_id{};
    bool expandable{false};
};

struct TimelineLayout {
    TimelineVersion version{0};
    bool preview{false};
    Rational frame_rate{30, 1};
    std::vector<TrackLayoutRow> rows{};
};

struct HierarchyQuery {
    std::optional<FrameRange> visible_range{};
    bool include_hidden{false};
};

struct TimelineHierarchyNode {
    UUID128 id{};
    std::string kind{};
    std::string name{};
    UUID128 parent_id{};
    int depth{0};
    bool expandable{false};
    bool has_children{false};
    TrackLinkState link_state{TrackLinkState::None};
    std::optional<UUID128> linked_origin_id{};
    std::vector<TimelineHierarchyNode> children{};
};

struct TimelineHierarchyRow {
    UUID128 id{};
    UUID128 parent_id{};
    int depth{0};
    std::string kind{};
    std::string name{};
    bool expandable{false};
    bool has_children{false};
    TrackLinkState link_state{TrackLinkState::None};
    std::optional<UUID128> linked_origin_id{};
};

struct NodeSocketSnapshot {
    int index{0};
    std::string name{};
    SocketType type{SocketType::Media};
    bool is_field{false};
    bool connected{false};
    std::string connected_node{};
    int connected_socket{0};
};

struct NodeParamSnapshot {
    std::string id{};
    std::string label{};
    std::string mode{"constant"};
    std::optional<ParamValue> value{};
    std::optional<NodeId> field_node{};
    int field_socket{-1};
    std::optional<FieldDomain> domain{};
    bool accepts_field{false};
};

struct NodeGroupNodeSnapshot {
    NodeId id{};
    std::string type{};
    std::string name{};
    float x{0.0F};
    float y{0.0F};
    std::vector<NodeSocketSnapshot> inputs{};
    std::vector<NodeSocketSnapshot> outputs{};
    std::vector<NodeParamSnapshot> params{};
    std::string cache_state{};
    std::string error{};
    bool is_frame{false};
    bool is_reroute{false};
    bool is_switch{false};
    bool is_compare{false};
    bool is_boolean{false};
};

struct NodeGroupEdgeSnapshot {
    NodeId from_node{};
    int from_socket{0};
    NodeId to_node{};
    int to_socket{0};
    SocketType type{SocketType::Media};
};

struct NodeGroupSnapshot {
    NodeGroupId id{};
    std::string name{};
    std::string asset_id{};
    std::vector<NodeGroupNodeSnapshot> nodes{};
    std::vector<NodeGroupEdgeSnapshot> links{};
};

struct NodeSocketDescriptor {
    std::string name{};
    SocketType type{SocketType::Media};
    bool is_field{false};
};

struct TimelineHierarchySnapshot {
    TimelineId id{};
    TimelineVersion version{0};
    bool preview{false};
    Rational frame_rate{30, 1};
    FrameNumber duration{0};
    std::vector<TimelineHierarchyNode> roots{};
    std::vector<TimelineHierarchyRow> rows{};
};

struct LayerInput {
    ClipId clip_id{};
    TrackId track_id{};
    int layer{0};
    FrameRange effective_range{};
    std::optional<TransitionId> transition_id{};
    ClipId other_clip_id{};
    float transition_progress{0.0F};
};

struct AudioInput {
    ClipId clip_id{};
    TrackId track_id{};
    int layer{0};
    FrameRange effective_range{};
    int sample_rate{48000};
    float gain{1.0F};
    std::optional<TrackId> parent_track_id{};
};

struct FrameComposition {
    FrameNumber frame{0};
    std::vector<LayerInput> video_layers{};
    std::vector<AudioInput> audio_layers{};
};

enum class ParamValueType {
    Int,
    Float,
    Bool,
    String,
};

enum class NodeTier {
    Clip,
    Processing,
    Render,
    Action,
};

struct EnumOption {
    std::string value{};
    std::string label{};
};

struct ParamDescriptor {
    std::string id{};
    std::string label{};
    ParamValueType type{ParamValueType::Float};
    ParamValue default_value{};
    std::optional<double> min{};
    std::optional<double> max{};
    double step{0.0};
    bool animatable{false};
    std::vector<EnumOption> options{};
};

struct EffectDescriptor {
    EffectType type{EffectType::Custom};
    std::string name{};
    std::vector<ParamDescriptor> params{};
    std::vector<std::string> tags{};
    bool available{true};
    std::string unavailable_reason{};
    std::string type_id{};
    std::uint32_t type_version{1};
};

struct TransitionDescriptor {
    TransKind kind{TransKind::CrossDissolve};
    std::string name{};
    std::vector<ParamDescriptor> params{};
    std::vector<std::string> tags{};
    bool available{true};
    std::string unavailable_reason{};
    std::string type_id{};
    std::uint32_t type_version{1};
};

struct PluginDiagnostic {
    std::string path{};
    std::string plugin_id{};
    std::string code{};
    std::string message{};
};

struct NodeCatalogEntry {
    std::string type{};
    std::string label{};
    std::string category{};
    std::vector<NodeSocketDescriptor> inputs{};
    std::vector<NodeSocketDescriptor> outputs{};
    std::vector<ParamDescriptor> params{};
    bool is_frame{false};
    bool is_reroute{false};
    bool is_switch{false};
    bool is_compare{false};
    bool is_boolean{false};
    std::uint32_t type_version{1};
    NodeTier tier{NodeTier::Render};
};

struct MediaAttributeDescriptor {
    std::string id{};
    std::string type{};
    FieldDomain domain{FieldDomain::Frame};
};

struct FieldNodeDescriptor {
    std::string type{};
    std::string name{};
    FieldDomain domain{FieldDomain::Frame};
    std::vector<ParamDescriptor> params{};
};

struct CommandResult {
    TimelineVersion version{0};
    std::vector<UUID128> affected{};
};

struct MediaTagSnapshot {
    std::string key{};
    std::string label{};
    float confidence{0.0F};

    bool operator==(const MediaTagSnapshot&) const noexcept = default;
};

struct SemanticSegmentSnapshot {
    std::string id{};
    FrameRange range{};
    std::string label{};
    float confidence{0.0F};
    std::vector<std::string> keywords{};

    bool operator==(const SemanticSegmentSnapshot&) const noexcept = default;
};

struct MediaSemanticIndexSnapshot {
    int indexed_segments{0};
    bool local{true};
    bool cloud{false};
    std::string status{"idle"};

    bool operator==(const MediaSemanticIndexSnapshot&) const noexcept = default;
};

struct MediaAsset {
    MediaId id{};
    std::string path{};
    std::string name{};
    MediaType type{MediaType::Video};
    Resolution resolution{};
    Rational frame_rate{30, 1};
    FrameNumber duration{0};
    int sample_rate{0};
    bool offline{false};
    ProxyMode proxy_mode{ProxyMode::Original};
    std::vector<MediaTagSnapshot> tags{};
    bool ai_generated{false};
    std::vector<SemanticSegmentSnapshot> segments{};
    MediaSemanticIndexSnapshot semantic_index{};
    std::string thumbnail_path{};
};

struct ThumbnailResult {
    FrameNumber frame{0};
    Resolution resolution{};
    std::vector<std::uint8_t> rgba8{};

    [[nodiscard]] bool valid() const noexcept {
        return resolution.valid() &&
               rgba8.size() >= static_cast<std::size_t>(resolution.width) * resolution.height * 4U;
    }
};

struct ClipThumbnailRequest {
    ClipId clip_id{};
    std::vector<FrameNumber> timeline_frames{};
    int width{160};
    int height{90};
};

struct ClipThumbnail {
    FrameNumber timeline_frame{0};
    FrameNumber source_frame{0};
    Resolution resolution{};
    std::vector<std::uint8_t> rgba8{};

    [[nodiscard]] bool valid() const noexcept {
        return resolution.valid() &&
               rgba8.size() >= static_cast<std::size_t>(resolution.width) * resolution.height * 4U;
    }
};

struct AudioWaveformQuery {
    ClipId clip_id{};
    int buckets{256};
};

struct AudioWaveformSnapshot {
    ClipId clip_id{};
    int buckets{0};
    std::vector<float> min_peaks{};
    std::vector<float> max_peaks{};
    bool available{false};
};

struct MediaSearchQuery {
    std::string text{};
    std::optional<std::string> tag{};
};

struct ChangeChip {
    std::string label{};
    std::string kind{};
};

struct DiffEntry {
    std::string entity_type{};
    UUID128 entity_id{};
    std::string path{};
    std::string before{};
    std::string after{};
};

struct CommitSnapshot {
    std::string hash{};
    std::string full_hash{};
    std::string message{};
    std::string time{};
    std::string author{};
    std::string branch{"main"};
    std::string status{"past"};
    std::vector<ChangeChip> changes{};
    std::vector<DiffEntry> diff{};
    bool can_rollback{false};
};

struct BranchSnapshot {
    std::string name{};
    std::string head_hash{};
    bool current{false};
};

enum class JobKind {
    Export,
    MediaImport,
    ProjectSave,
    Analysis,
    Thumbnail,
    Other,
};

struct ExportRequest {
    FrameRange range{};
    std::filesystem::path output_path{};
    OutputSpec output{};
    std::string container{};
    std::string video_codec{};
    std::string audio_codec{};
    std::optional<std::uint64_t> video_bitrate{};
};

struct JobSnapshot {
    JobId id{};
    ProgressState state{ProgressState::Queued};
    FrameNumber completed{0};
    FrameNumber total{0};
    std::string message{};
    std::optional<std::filesystem::path> output_path{};
};

struct ExportFormatDescriptor {
    std::string container{};
    std::string display_name{};
    std::vector<std::string> video_codecs{};
    std::vector<std::string> audio_codecs{};
    bool hardware_accelerated{false};
};

struct PlaybackSnapshot {
    bool playing{false};
    FrameNumber current_frame{0};
    FrameRange playback_range{};
    bool loop{false};
};

struct PreviewFrame {
    TimelineId timeline_id{};
    TimelineVersion timeline_version{0};
    FrameNumber frame{0};
    Rational frame_rate{30, 1};
    Resolution resolution{};
    PixelFormat pixel_format{PixelFormat::RGBA8Unorm};
    std::shared_ptr<const FrameData> image{};
    std::uint64_t sequence{0};
};

class PreviewSink {
   public:
    virtual ~PreviewSink() = default;
    virtual void on_frame(const PreviewFrame& frame) = 0;
};

struct AudioBuffer {
    int sample_rate{48000};
    int channels{2};
    // Absolute timeline sample index of the first frame in samples.
    std::int64_t start_sample{0};
    std::uint64_t sequence{0};
    // Interleaved float32 PCM in [-1, 1].
    std::vector<float> samples{};
};

class AudioSink {
   public:
    virtual ~AudioSink() = default;
    virtual base::Status submit(const AudioBuffer& buffer) = 0;
    virtual void flush() = 0;
    // Number of sample frames played since the most recent flush().
    [[nodiscard]] virtual std::int64_t played_samples() const = 0;
    // Number of sample frames submitted but not yet played.
    [[nodiscard]] virtual std::int64_t queued_samples() const = 0;
};

enum class EventKind {
    ProjectChanged,
    ProjectSaved,
    TimelineChanged,
    PreviewTimelineChanged,
    SelectionChanged,
    PlayheadChanged,
    PlaybackStateChanged,
    MediaLibraryChanged,
    MediaImportProgress,
    ExportProgress,
    ExportFinished,
    Error,
};

struct EventFilter {
    std::vector<EventKind> kinds{};

    [[nodiscard]] bool accepts(EventKind kind) const {
        return kinds.empty() || std::find(kinds.begin(), kinds.end(), kind) != kinds.end();
    }
};

struct Event {
    EventKind kind{EventKind::Error};
    TimelineVersion timeline_version{0};
    std::vector<UUID128> affected{};
    std::string message{};
};

struct JobProgressEvent {
    JobId job_id{};
    JobKind kind{JobKind::Export};
    ProgressState state{ProgressState::Running};
    FrameNumber frame{0};
    FrameNumber total{0};
    std::string message{};
};

using EventHandler = std::function<void(const Event&)>;
using JobEventHandler = std::function<void(const JobProgressEvent&)>;

class EventDispatcher {
   public:
    virtual ~EventDispatcher() = default;
    virtual void post(std::function<void()> task) = 0;
};

struct CodecCapability {
    std::string codec{};
    VideoCodecBackendKind backend{VideoCodecBackendKind::Auto};
    bool hardware{false};
};

struct Capabilities {
    std::vector<CodecCapability> video_decoders{};
    std::vector<CodecCapability> video_encoders{};
    bool audio_playback{false};
    bool audio_export{false};
    bool gpu_preview{false};
    bool ai_effects{false};
};

}  // namespace rookie::nle
