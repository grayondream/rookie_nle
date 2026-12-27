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
    std::string display_name{};
    FrameRange active_range{};
    ParamSetSnapshot params{};
};

struct TransitionSnapshot {
    TransitionId id{};
    Boundary boundary{Boundary::Out};
    TransKind kind{TransKind::CrossDissolve};
    FrameNumber duration{0};
    ParamSetSnapshot params{};
};

struct ClipSnapshot {
    ClipId id{};
    TrackId track_id{};
    std::string name{};
    ClipSourceSnapshot source{};
    FrameRange timeline_range{};
    FrameRange source_range{};
    Rational speed{1, 1};
    ClipFlags flags{};
    std::vector<EffectSnapshot> effects{};
    std::vector<TransitionSnapshot> transitions{};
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

struct TimelineSnapshot {
    TimelineId id{};
    TimelineVersion version{0};
    Rational frame_rate{30, 1};
    FrameNumber duration{0};
    std::vector<TrackSnapshot> tracks{};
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
    std::optional<TrackId> parent_track_id{};
    int layer{0};
    FrameRange effective_range{};
    int sample_rate{48000};
    float gain{1.0F};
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
};

struct TransitionDescriptor {
    TransKind kind{TransKind::CrossDissolve};
    std::string name{};
    std::vector<ParamDescriptor> params{};
    std::vector<std::string> tags{};
    bool available{true};
    std::string unavailable_reason{};
};

struct CommandResult {
    TimelineVersion version{0};
    std::vector<UUID128> affected{};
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
        return kinds.empty() ||
               std::find(kinds.begin(), kinds.end(), kind) != kinds.end();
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
