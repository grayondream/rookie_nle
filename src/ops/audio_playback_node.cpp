#include "ops/audio_playback_node.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "media/audio_decoder.h"
#include "media/media_validation.h"
#include "timeline/audio.h"

namespace rookie::nle {
namespace {

constexpr int kOutputChannels = 2;
constexpr std::int64_t kChunkFrames = 1024;
constexpr std::int64_t kMaxQueuedFrames = 4800;

struct AudioClipStream {
    MediaRef media{};
    FrameRange timeline_range{0, 0};
    FrameRange source_range{0, 0};
    Rational source_frame_rate{30, 1};
    Rational speed{1, 1};
    std::filesystem::path path{};
    std::int64_t timeline_start_sample{0};
    std::int64_t timeline_end_sample{0};
    std::int64_t source_start_sample{0};
    std::int64_t source_end_sample{0};
    float gain{1.0f};
    std::optional<AudioDecoder> decoder{};
    bool unavailable{false};
    bool started{false};
    bool eof{false};
    std::int64_t pcm_start_sample{0};
    std::vector<float> pcm{};

    [[nodiscard]] std::int64_t pcm_frames() const noexcept {
        return static_cast<std::int64_t>(pcm.size()) /
               static_cast<std::int64_t>(kOutputChannels);
    }

    [[nodiscard]] std::int64_t source_sample_for(std::int64_t timeline_sample) const noexcept {
        using Wide = __int128_t;
        const std::int64_t local_sample = timeline_sample - timeline_start_sample;
        const Wide scaled =
            static_cast<Wide>(local_sample) * static_cast<Wide>(speed.num);
        const std::int64_t offset =
            static_cast<std::int64_t>(scaled / static_cast<Wide>(speed.den));
        return source_start_sample + offset;
    }

    void ensure_source(std::int64_t source_sample, std::int64_t frame_count) {
        if (unavailable || frame_count <= 0) {
            return;
        }
        if (!decoder.has_value()) {
            AudioDecodeOptions options;
            options.stream_index = -1;
            options.target_sample_rate = info_sample_rate;
            options.target_channels = kOutputChannels;
            auto opened = AudioDecoder::open(path, options);
            if (!opened.ok()) {
                unavailable = true;
                return;
            }
            decoder.emplace(std::move(opened).value());
        }
        const bool discontinuity =
            !started || source_sample < pcm_start_sample ||
            source_sample > pcm_start_sample + pcm_frames();
        if (discontinuity) {
            const base::Status seek = decoder->seek_sample(source_sample);
            if (!seek.ok()) {
                unavailable = true;
                return;
            }
            pcm.clear();
            pcm_start_sample = source_sample;
            started = true;
            eof = false;
        }
        const std::int64_t needed_end = source_sample + frame_count;
        while (pcm_start_sample + pcm_frames() < needed_end && !eof) {
            auto decoded = decoder->decode_next();
            if (!decoded.ok()) {
                unavailable = true;
                pcm.clear();
                return;
            }
            if (!decoded.value().has_value()) {
                eof = true;
                break;
            }
            AudioPcmChunk chunk = std::move(*decoded.value());
            const std::int64_t chunk_frames =
                static_cast<std::int64_t>(chunk.samples.size()) /
                static_cast<std::int64_t>(chunk.channels);
            if (chunk_frames <= 0) {
                continue;
            }
            const std::int64_t chunk_end = chunk.start_sample + chunk_frames;
            const std::int64_t write_pos = pcm_start_sample + pcm_frames();
            if (chunk_end <= write_pos) {
                continue;
            }
            if (chunk.start_sample > write_pos) {
                const std::int64_t gap = chunk.start_sample - write_pos;
                pcm.insert(pcm.end(), static_cast<std::size_t>(gap * kOutputChannels), 0.0f);
            }
            const std::int64_t skip =
                std::max<std::int64_t>(0, write_pos - chunk.start_sample);
            const std::size_t skip_samples =
                static_cast<std::size_t>(skip) * static_cast<std::size_t>(chunk.channels);
            if (skip_samples >= chunk.samples.size()) {
                continue;
            }
            // Keep the full decoded remainder; the next mix chunk continues from the
            // leftover samples instead of discarding the tail of this decoder chunk.
            if (chunk.channels == kOutputChannels) {
                pcm.insert(pcm.end(),
                           chunk.samples.begin() +
                               static_cast<std::ptrdiff_t>(skip_samples),
                           chunk.samples.end());
            } else {
                const std::size_t available_samples = chunk.samples.size() - skip_samples;
                const std::int64_t frames =
                    static_cast<std::int64_t>(available_samples) / chunk.channels;
                for (std::int64_t frame = 0; frame < frames; ++frame) {
                    const std::size_t base =
                        skip_samples + static_cast<std::size_t>(frame * chunk.channels);
                    for (int channel = 0; channel < kOutputChannels; ++channel) {
                        const int source_channel = channel < chunk.channels ? channel : 0;
                        pcm.push_back(chunk.samples[base +
                                                    static_cast<std::size_t>(source_channel)]);
                    }
                }
            }
        }
    }

    void mix_into(std::vector<float>& output, std::int64_t chunk_start_sample,
                  std::int64_t chunk_frames, std::int64_t timeline_sample) {
        const std::int64_t overlap_start = std::max(timeline_sample, timeline_start_sample);
        const std::int64_t overlap_end =
            std::min(timeline_sample + chunk_frames, timeline_end_sample);
        if (overlap_end <= overlap_start) {
            return;
        }
        const std::int64_t first_source = source_sample_for(overlap_start);
        const std::int64_t last_source = source_sample_for(overlap_end - 1);
        if (last_source < source_start_sample || first_source >= source_end_sample) {
            return;
        }
        const std::int64_t needed_start = std::max(first_source, source_start_sample);
        const std::int64_t needed_end =
            std::min(last_source + 1, source_end_sample);
        ensure_source(needed_start, needed_end - needed_start);
        if (unavailable || pcm.empty()) {
            return;
        }
        for (std::int64_t timeline_frame = overlap_start; timeline_frame < overlap_end;
             ++timeline_frame) {
            const std::int64_t source_sample = source_sample_for(timeline_frame);
            if (source_sample < source_start_sample || source_sample >= source_end_sample) {
                continue;
            }
            const std::int64_t buffer_offset = source_sample - pcm_start_sample;
            if (buffer_offset < 0 || buffer_offset >= pcm_frames()) {
                continue;
            }
            const std::size_t output_base =
                static_cast<std::size_t>((timeline_frame - timeline_sample) * kOutputChannels);
            const std::size_t source_base =
                static_cast<std::size_t>(buffer_offset) *
                static_cast<std::size_t>(kOutputChannels);
            for (int channel = 0; channel < kOutputChannels; ++channel) {
                output[output_base + static_cast<std::size_t>(channel)] +=
                    pcm[source_base + static_cast<std::size_t>(channel)] * gain;
            }
        }
        const std::int64_t next_timeline_sample = timeline_sample + chunk_frames;
        if (next_timeline_sample < timeline_end_sample) {
            const std::int64_t next_source = source_sample_for(next_timeline_sample);
            std::int64_t drop = std::clamp<std::int64_t>(
                next_source - pcm_start_sample, 0, pcm_frames());
            if (drop > 0) {
                pcm.erase(pcm.begin(),
                          pcm.begin() + static_cast<std::ptrdiff_t>(
                                             drop * kOutputChannels));
                pcm_start_sample += drop;
            }
        } else {
            pcm.clear();
            started = false;
        }
        (void)chunk_start_sample;
    }

    int info_sample_rate{48000};
};

std::vector<const Track*> audible_audio_tracks(const Timeline& timeline) {
    struct Candidate {
        const Track* track;
        const Track* parent;
    };
    std::vector<Candidate> candidates;
    for (const Track& track : timeline.tracks) {
        if (track.kind != TrackKind::Audio || !track.enabled) {
            continue;
        }
        const Track* parent = nullptr;
        if (track.parent_id.has_value()) {
            parent = timeline.find_track(*track.parent_id);
            if (parent == nullptr || parent->kind != TrackKind::Video ||
                !parent->enabled) {
                continue;
            }
        }
        candidates.push_back(Candidate{&track, parent});
    }
    bool any_audio_solo = false;
    for (const Candidate& candidate : candidates) {
        if (candidate.track->solo ||
            (candidate.parent != nullptr && candidate.parent->solo)) {
            any_audio_solo = true;
            break;
        }
    }
    std::vector<const Track*> audible;
    audible.reserve(candidates.size());
    for (const Candidate& candidate : candidates) {
        if (candidate.track->muted) {
            continue;
        }
        if (candidate.parent != nullptr && candidate.parent->muted) {
            continue;
        }
        const bool soloed = candidate.track->solo ||
                            (candidate.parent != nullptr && candidate.parent->solo);
        if (any_audio_solo && !soloed) {
            continue;
        }
        audible.push_back(candidate.track);
    }
    return audible;
}

}  // namespace

struct AudioPlaybackNode::Impl {
    Timeline timeline{};
    std::filesystem::path media_root{};
    FrameRange range{0, 0};
    Rational frame_rate{30, 1};
    int sample_rate{48000};
    std::shared_ptr<AudioSink> sink{};
    std::shared_ptr<AudioPlaybackClock> clock{};
    std::shared_ptr<std::atomic<std::uint64_t>> active_generation{};
    std::uint64_t generation{0};
    std::vector<AudioClipStream> streams{};
};

AudioPlaybackNode::AudioPlaybackNode(
    NodeId id, Timeline timeline, std::filesystem::path media_root, FrameRange range,
    Rational frame_rate, int sample_rate, std::shared_ptr<AudioSink> sink,
    std::shared_ptr<AudioPlaybackClock> clock,
    std::shared_ptr<std::atomic<std::uint64_t>> active_generation, std::uint64_t generation)
    : OperationNode(id), impl_(std::make_unique<Impl>()) {
    impl_->timeline = std::move(timeline);
    impl_->media_root = std::move(media_root);
    impl_->range = range;
    impl_->frame_rate = frame_rate;
    impl_->sample_rate = sample_rate;
    impl_->sink = std::move(sink);
    impl_->clock = std::move(clock);
    impl_->active_generation = std::move(active_generation);
    impl_->generation = generation;
}

AudioPlaybackNode::~AudioPlaybackNode() = default;

OperationNodeDescriptor AudioPlaybackNode::describe() {
    OperationNodeDescriptor result;
    result.stable_type = "audio_playback";
    result.inputs = {{"timeline", "timeline_snapshot"}};
    result.outputs = {{"audio", "pcm_stream"}};
    result.resources = operation_resources(
        {OperationResource::Cpu, OperationResource::Decoder, OperationResource::Io});
    result.stateful = true;
    return result;
}

OperationNodeDescriptor AudioPlaybackNode::descriptor() const {
    return describe();
}

base::Status AudioPlaybackNode::execute(OperationContext& context) {
    if (impl_->sink == nullptr || impl_->clock == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio playback sink is not configured");
    }
    if (impl_->sample_rate <= 0 || !impl_->frame_rate.valid() ||
        impl_->frame_rate.num <= 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "audio playback format is invalid");
    }
    const std::int64_t start_sample =
        audio_sample_for_frame(impl_->range.start, impl_->frame_rate, impl_->sample_rate);
    const std::int64_t end_sample =
        audio_sample_for_frame(impl_->range.end(), impl_->frame_rate, impl_->sample_rate);
    const std::int64_t total_frames = end_sample - start_sample;
    if (total_frames <= 0) {
        impl_->clock->set_played_samples(0);
        return base::Status::success();
    }

    for (const Track* track : audible_audio_tracks(impl_->timeline)) {
        for (const Clip& clip : track->clips) {
            const MediaRef* media = clip.media_source();
            if (media == nullptr || media->offline || clip.flags.offline) {
                continue;
            }
            if (!clip.timeline_range.intersect(impl_->range).has_value()) {
                continue;
            }
            const std::int64_t timeline_start = audio_sample_for_frame(
                clip.timeline_range.start, impl_->frame_rate, impl_->sample_rate);
            const std::int64_t timeline_end = audio_sample_for_frame(
                clip.timeline_range.end(), impl_->frame_rate, impl_->sample_rate);
            const std::int64_t source_start = audio_sample_for_frame(
                clip.source_range.start, clip.source_frame_rate, impl_->sample_rate);
            const std::int64_t source_duration = audio_sample_for_frame(
                clip.source_range.duration, clip.source_frame_rate, impl_->sample_rate);
            if (source_duration <= 0 || timeline_end <= timeline_start) {
                continue;
            }
            AudioClipStream stream;
            stream.media = *media;
            stream.timeline_range = clip.timeline_range;
            stream.source_range = clip.source_range;
            stream.source_frame_rate = clip.source_frame_rate;
            stream.speed = clip.speed;
            stream.path = impl_->media_root.empty()
                              ? std::filesystem::path{media->path}
                              : resolve_project_path(media->path, impl_->media_root);
            stream.timeline_start_sample = timeline_start;
            stream.timeline_end_sample = timeline_end;
            stream.source_start_sample = source_start;
            stream.source_end_sample = source_start + source_duration;
            stream.info_sample_rate = impl_->sample_rate;
            impl_->streams.push_back(std::move(stream));
        }
    }

    std::int64_t next_sample = start_sample;
    std::uint64_t sequence = 0;
    auto fill_queue = [&]() -> base::Status {
        while (next_sample < end_sample) {
            if (context.cancelled() ||
                (impl_->active_generation != nullptr &&
                 impl_->active_generation->load() != impl_->generation)) {
                return base::Status::error(base::ErrorCode::kCancelled,
                                           "audio playback cancelled");
            }
            if (impl_->sink->queued_samples() >= kMaxQueuedFrames) {
                break;
            }
            const std::int64_t chunk_frames =
                std::min(kChunkFrames, end_sample - next_sample);
            std::vector<float> mixed(
                static_cast<std::size_t>(chunk_frames * kOutputChannels), 0.0f);
            for (AudioClipStream& stream : impl_->streams) {
                stream.mix_into(mixed, next_sample, chunk_frames, next_sample);
            }
            for (float& sample : mixed) {
                sample = std::clamp(sample, -1.0f, 1.0f);
            }
            AudioBuffer buffer;
            buffer.sample_rate = impl_->sample_rate;
            buffer.channels = kOutputChannels;
            buffer.start_sample = next_sample;
            buffer.sequence = sequence++;
            buffer.samples = std::move(mixed);
            const base::Status submitted = impl_->sink->submit(buffer);
            if (!submitted.ok()) {
                return submitted;
            }
            next_sample += chunk_frames;
        }
        return base::Status::success();
    };

    while (true) {
        if (context.cancelled() ||
            (impl_->active_generation != nullptr &&
             impl_->active_generation->load() != impl_->generation)) {
            return base::Status::error(base::ErrorCode::kCancelled,
                                       "audio playback cancelled");
        }
        const base::Status filled = fill_queue();
        if (!filled.ok()) {
            return filled;
        }
        const std::int64_t played =
            std::clamp<std::int64_t>(impl_->sink->played_samples(), 0, total_frames);
        impl_->clock->set_played_samples(played);
        const std::int64_t queued = impl_->sink->queued_samples();
        if (next_sample >= end_sample && queued <= 0 && played >= total_frames) {
            impl_->clock->set_played_samples(total_frames);
            return base::Status::success();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

}  // namespace rookie::nle
