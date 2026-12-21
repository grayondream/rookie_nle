#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "command/edit_session.h"
#include "command/timeline_registry.h"
#include "schedule/render_scheduler.h"

namespace rookie::nle {
namespace {

struct Fixture {
    Timeline timeline;
    TrackId track_id;
    ClipId clip_id;
};

Fixture make_fixture(FrameNumber duration, bool with_unsupported_effect = false,
                     bool offline = false) {
    Fixture fixture;
    fixture.timeline.id = generate_uuid_v7();
    fixture.timeline.project_frame_rate = Rational{30, 1};
    fixture.timeline.version = 1;
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    fixture.track_id = track.id;
    fixture.timeline.add_track(track);

    Clip clip;
    clip.id = generate_uuid_v7();
    fixture.clip_id = clip.id;
    MediaRef media;
    media.path = offline ? "missing.mp4" : "media/a.mp4";
    media.resolution = {8, 4};
    media.offline = offline;
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, duration};
    clip.timeline_range = FrameRange{0, duration};
    if (with_unsupported_effect) {
        Effect effect;
        effect.id = generate_uuid_v7();
        effect.type = EffectType::ModelGeneric;
        clip.effects.push_back(effect);
    }
    fixture.timeline.add_clip(track.id, clip);
    return fixture;
}

OutputSpec small_spec() {
    OutputSpec spec;
    spec.resolution = {8, 4};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    return spec;
}

TEST(RenderSchedulerTest, ExportIsDeterministicAndReportsCompletion) {
    const Fixture fixture = make_fixture(6);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(std::make_shared<const Timeline>(fixture.timeline));
    RenderScheduler scheduler(registry);

    RenderRequest request;
    request.timeline_version = fixture.timeline.version;
    request.range = FrameRange{0, 6};
    request.output = small_spec();
    request.mode = RenderMode::Export;

    std::vector<ProgressState> states;
    request.on_progress = [&states](const Progress& progress) {
        states.push_back(progress.state);
    };

    RenderHandle first = scheduler.submit(request);
    first.wait();
    const RenderReport report = first.report();
    EXPECT_TRUE(first.done());
    EXPECT_EQ(report.completed_frames, 6);
    EXPECT_EQ(report.skipped_frames, 0);
    EXPECT_TRUE(report.errors.empty());
    EXPECT_FALSE(report.cancelled);
    ASSERT_FALSE(states.empty());
    EXPECT_EQ(states.back(), ProgressState::Completed);

    RenderRequest second_request = request;
    second_request.on_progress = nullptr;
    RenderHandle second = scheduler.submit(second_request);
    second.wait();
    EXPECT_EQ(second.report().output_hash, report.output_hash);
}

TEST(RenderSchedulerTest, StrictModeStopsOnFirstFrameError) {
    const Fixture fixture = make_fixture(4, true);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(std::make_shared<const Timeline>(fixture.timeline));
    RenderScheduler scheduler(registry);

    RenderRequest request;
    request.timeline_version = fixture.timeline.version;
    request.range = FrameRange{0, 4};
    request.output = small_spec();
    request.mode = RenderMode::Export;

    RenderHandle tolerant = scheduler.submit(request);
    tolerant.wait();
    const RenderReport tolerant_report = tolerant.report();
    EXPECT_EQ(tolerant_report.completed_frames, 0);
    EXPECT_EQ(tolerant_report.skipped_frames, 4);
    ASSERT_FALSE(tolerant_report.errors.empty());
    EXPECT_EQ(tolerant_report.errors.front().category, ErrorCategory::Frame);

    request.strict_mode = true;
    RenderHandle strict = scheduler.submit(request);
    strict.wait();
    const RenderReport strict_report = strict.report();
    EXPECT_EQ(strict_report.completed_frames, 0);
    EXPECT_EQ(strict_report.skipped_frames, 0);
    EXPECT_EQ(strict_report.errors.size(), 1U);
    EXPECT_EQ(strict.state(), ProgressState::Failed);
}

TEST(RenderSchedulerTest, CancellationFinishesWithCancelledProgress) {
    const Fixture fixture = make_fixture(40);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(std::make_shared<const Timeline>(fixture.timeline));
    RenderSchedulerConfig config;
    config.frame_delay = std::chrono::microseconds(2000);
    RenderScheduler scheduler(registry, GraphBuilderOptions{}, config);

    RenderRequest request;
    request.timeline_version = fixture.timeline.version;
    request.range = FrameRange{0, 40};
    request.output = small_spec();
    request.mode = RenderMode::Export;

    std::vector<ProgressState> states;
    std::mutex states_mutex;
    request.on_progress = [&](const Progress& progress) {
        const std::lock_guard<std::mutex> lock(states_mutex);
        states.push_back(progress.state);
    };

    RenderHandle handle = scheduler.submit(request);
    std::this_thread::sleep_for(std::chrono::milliseconds(8));
    handle.cancel();
    handle.wait();
    const RenderReport report = handle.report();
    EXPECT_TRUE(report.cancelled);
    EXPECT_EQ(handle.state(), ProgressState::Cancelled);
    EXPECT_LT(report.completed_frames, 40);
    std::lock_guard<std::mutex> lock(states_mutex);
    ASSERT_FALSE(states.empty());
    EXPECT_EQ(states.back(), ProgressState::Cancelled);
}

TEST(RenderSchedulerTest, DeduplicatesIdenticalInFlightRequests) {
    const Fixture fixture = make_fixture(12);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(std::make_shared<const Timeline>(fixture.timeline));
    RenderSchedulerConfig config;
    config.frame_delay = std::chrono::microseconds(3000);
    RenderScheduler scheduler(registry, GraphBuilderOptions{}, config);

    RenderRequest request;
    request.timeline_version = fixture.timeline.version;
    request.range = FrameRange{0, 12};
    request.output = small_spec();
    request.mode = RenderMode::Export;

    RenderHandle first = scheduler.submit(request);
    RenderHandle second = scheduler.submit(request);
    EXPECT_EQ(first, second);
    first.wait();
    RenderHandle third = scheduler.submit(request);
    EXPECT_NE(first, third);
    third.wait();
}

TEST(RenderSchedulerTest, PauseAndResumeContinueFromNextFrame) {
    const Fixture fixture = make_fixture(20);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(std::make_shared<const Timeline>(fixture.timeline));
    RenderSchedulerConfig config;
    config.frame_delay = std::chrono::microseconds(2000);
    RenderScheduler scheduler(registry, GraphBuilderOptions{}, config);

    RenderRequest request;
    request.timeline_version = fixture.timeline.version;
    request.range = FrameRange{0, 20};
    request.output = small_spec();
    request.mode = RenderMode::Export;
    RenderHandle handle = scheduler.submit(request);
    handle.pause();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const FrameNumber paused_at = handle.report().completed_frames;
    EXPECT_LT(paused_at, 20);
    handle.resume();
    handle.wait();
    EXPECT_EQ(handle.report().completed_frames, 20);
    EXPECT_EQ(handle.state(), ProgressState::Completed);
}

class ManualClock : public PlaybackClock {
public:
    explicit ManualClock(FrameNumber start) : frame_(start) {}
    [[nodiscard]] FrameNumber current_frame() const override {
        return frame_.load();
    }
    [[nodiscard]] bool is_audio_driven() const override {
        return false;
    }
    void set(FrameNumber frame) {
        frame_.store(frame);
    }

private:
    std::atomic<FrameNumber> frame_;
};

TEST(RenderSchedulerTest, PreviewDropsStaleFramesWhenClockJumps) {
    const Fixture fixture = make_fixture(30);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(std::make_shared<const Timeline>(fixture.timeline));
    RenderScheduler scheduler(registry);
    ManualClock clock(0);

    RenderRequest request;
    request.timeline_version = fixture.timeline.version;
    request.range = FrameRange{0, 30};
    request.output = small_spec();
    request.mode = RenderMode::Preview;
    request.on_progress = [&clock](const Progress& progress) {
        if (progress.state == ProgressState::Running) {
            clock.set(progress.frame + 5);
        }
    };
    RenderHandle handle = scheduler.start_preview(request, PlaybackContext{&clock, 48000});
    handle.wait();
    const RenderReport report = handle.report();
    EXPECT_EQ(handle.state(), ProgressState::Completed);
    EXPECT_GT(report.skipped_frames, 0);
    EXPECT_LT(report.completed_frames, 30);
}

TEST(RenderSchedulerTest, OfflineClipRendersBlackFramesWithoutLease) {
    const Fixture fixture = make_fixture(5, false, true);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(std::make_shared<const Timeline>(fixture.timeline));
    DecoderSessionPool pool;
    RenderScheduler scheduler(registry, GraphBuilderOptions{}, RenderSchedulerConfig{}, &pool);

    RenderRequest request;
    request.timeline_version = fixture.timeline.version;
    request.range = FrameRange{0, 5};
    request.output = small_spec();
    request.mode = RenderMode::Export;
    RenderHandle handle = scheduler.submit(request);
    handle.wait();
    EXPECT_EQ(handle.state(), ProgressState::Completed);
    EXPECT_EQ(handle.report().completed_frames, 5);
    EXPECT_TRUE(handle.report().errors.empty());
    EXPECT_EQ(pool.session_count(), 0U);
}

TEST(RenderSchedulerTest, MissingTimelineVersionFailsClearly) {
    auto registry = std::make_shared<TimelineRegistry>();
    RenderScheduler scheduler(registry);
    RenderRequest request;
    request.timeline_version = 99;
    request.range = FrameRange{0, 5};
    request.output = small_spec();
    request.mode = RenderMode::Export;
    RenderHandle handle = scheduler.submit(request);
    handle.wait();
    EXPECT_EQ(handle.state(), ProgressState::Failed);
    ASSERT_FALSE(handle.report().errors.empty());
    EXPECT_EQ(handle.report().errors.front().category, ErrorCategory::Fatal);
    EXPECT_EQ(handle.report().errors.front().code, base::ErrorCode::kNotFound);
}

TEST(RenderSchedulerTest, AcquiresAndReleasesSessionLeases) {
    const Fixture fixture = make_fixture(6);
    auto registry = std::make_shared<TimelineRegistry>();
    registry->publish(std::make_shared<const Timeline>(fixture.timeline));
    DecoderSessionPool pool;
    std::atomic<bool> saw_lease{false};
    RenderScheduler scheduler(registry, GraphBuilderOptions{}, RenderSchedulerConfig{}, &pool);

    RenderRequest request;
    request.timeline_version = fixture.timeline.version;
    request.range = FrameRange{0, 6};
    request.output = small_spec();
    request.mode = RenderMode::Export;
    request.on_progress = [&](const Progress& progress) {
        if (progress.state == ProgressState::Running && pool.session_count() > 0) {
            saw_lease.store(true);
        }
    };
    RenderHandle handle = scheduler.submit(request);
    handle.wait();
    EXPECT_TRUE(saw_lease.load());
    EXPECT_EQ(pool.session_count(), 0U);
}

}  // namespace
}  // namespace rookie::nle
