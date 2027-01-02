#include <dlfcn.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <thread>
#include <vector>

#include "graph/plan_compiler.h"
#include "media/video_encoder.h"
#include "nle/commands.h"
#include "nle/nle.h"
#include "plugin/plugin_render_node.h"

namespace rookie::nle {
namespace {

std::filesystem::path find_plugin() {
    const std::filesystem::path root = std::filesystem::current_path();
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator iterator(
             root / "build", std::filesystem::directory_options::skip_permission_denied, error),
         end;
         !error && iterator != end; iterator.increment(error)) {
        if (iterator->is_regular_file(error) && !error &&
            iterator->path().filename() == "librookie_nle_test_plugin.so") {
            return iterator->path();
        }
    }
    return {};
}

struct PluginDir {
    std::filesystem::path directory{};
    explicit PluginDir(const std::filesystem::path& source) {
        directory = std::filesystem::temp_directory_path() /
                    ("rookie_render_plugin_" + generate_uuid_v7().to_string());
        std::filesystem::create_directories(directory);
        std::error_code error;
        std::filesystem::copy_file(source, directory / source.filename(), error);
    }
    ~PluginDir() {
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }
};

void write_video(const std::filesystem::path& path) {
    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.codec = "mpeg4";
    options.bitrate = 400000;
    auto encoder = VideoEncoder::open(path, options);
    ASSERT_TRUE(encoder.ok()) << encoder.status().message();
    for (FrameNumber frame = 0; frame < 4; ++frame) {
        FrameData data;
        data.desc = PortDesc{
            MediaType::Video, PixelFormat::RGBA8Unorm, {16, 16}, Timebase{Rational{30, 1}}};
        data.source_frame = frame;
        data.bytes.assign(16 * 16 * 4, 0);
        for (std::size_t index = 0; index < data.bytes.size(); index += 4) {
            data.bytes[index] = static_cast<std::uint8_t>(30 + frame * 20);
            data.bytes[index + 1] = 90;
            data.bytes[index + 2] = 140;
            data.bytes[index + 3] = 255;
        }
        ASSERT_TRUE(encoder.value().write_frame(data).ok());
    }
    ASSERT_TRUE(encoder.value().finish().ok());
}

template <typename Predicate>
bool wait_for(NleSession& session, Predicate predicate,
              std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        session.events().poll_events();
        session.events().poll_job_events();
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    session.events().poll_events();
    session.events().poll_job_events();
    return predicate();
}

TEST(RenderBatchTest, PrepareOnceAndBatchRange) {
    const std::filesystem::path plugin = find_plugin();
    ASSERT_FALSE(plugin.empty());
    PluginDir directory(plugin);
    SessionOptions options;
    options.plugin_dirs = {directory.directory};
    auto opened = NleSession::open(options);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();

    const std::filesystem::path video_dir =
        std::filesystem::temp_directory_path() /
        ("rookie_render_video_" + generate_uuid_v7().to_string());
    std::filesystem::create_directories(video_dir);
    const std::filesystem::path video = video_dir / "in.mp4";
    write_video(video);
    ASSERT_TRUE(session->media().import_media({video}).ok());
    MediaId media_id{};
    ASSERT_TRUE(wait_for(*session, [&]() {
        auto assets = session->media().assets();
        if (!assets.ok() || assets.value().empty()) {
            return false;
        }
        media_id = assets.value().front().id;
        return true;
    }));

    AddTrackCommand add_track;
    add_track.kind = TrackKind::Video;
    add_track.name = "V1";
    auto track = session->edit().submit(add_track);
    ASSERT_TRUE(track.ok()) << track.status().message();
    const TrackId track_id{track.value().affected.front()};

    InsertClipCommand insert;
    insert.track = track_id;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 4};
    insert.source_range = FrameRange{0, 4};
    insert.link_audio = false;
    auto clip = session->edit().submit(insert);
    ASSERT_TRUE(clip.ok()) << clip.status().message();
    const ClipId clip_id{clip.value().affected.front()};

    AddModifierCommand modifier;
    modifier.clip = clip_id;
    modifier.type_id = "test.render.invert";
    auto added = session->edit().submit(modifier);
    ASSERT_TRUE(added.ok()) << added.status().message();

    const std::filesystem::path loaded_plugin = directory.directory / plugin.filename();
    void* handle = dlopen(loaded_plugin.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (handle == nullptr) {
        handle = dlopen(loaded_plugin.c_str(), RTLD_NOW);
    }
    ASSERT_NE(handle, nullptr);
    auto reset =
        reinterpret_cast<void (*)()>(dlsym(handle, "rookie_test_plugin_reset_render_stats"));
    auto prepare_count =
        reinterpret_cast<int (*)()>(dlsym(handle, "rookie_test_plugin_prepare_count"));
    auto batch_calls =
        reinterpret_cast<int (*)()>(dlsym(handle, "rookie_test_plugin_render_batch_calls"));
    auto frame_count =
        reinterpret_cast<int (*)()>(dlsym(handle, "rookie_test_plugin_render_frame_count"));
    ASSERT_NE(reset, nullptr);
    ASSERT_NE(prepare_count, nullptr);
    ASSERT_NE(batch_calls, nullptr);
    ASSERT_NE(frame_count, nullptr);
    reset();

    ExportRequest request;
    request.range = FrameRange{0, 4};
    request.output.resolution = {16, 16};
    request.output.frame_rate = Rational{30, 1};
    request.output.pixel_format = PixelFormat::RGBA8Unorm;
    request.output_path = video_dir / "out.mp4";
    request.container = "mp4";
    request.video_codec = "mpeg4";
    request.video_bitrate = 800000;
    auto submitted = session->export_jobs().submit(request);
    ASSERT_TRUE(submitted.ok()) << submitted.status().message();
    const JobId job_id = submitted.value();
    ASSERT_TRUE(wait_for(
        *session,
        [&]() {
            auto job = session->export_jobs().job(job_id);
            return job.ok() && job.value().state == ProgressState::Completed;
        },
        std::chrono::milliseconds(8000)));
    EXPECT_EQ(prepare_count(), 1);
    EXPECT_LT(batch_calls(), 4);
    EXPECT_EQ(frame_count(), 4);
    dlclose(handle);
    std::error_code error;
    std::filesystem::remove_all(video_dir, error);
}

TEST(RenderBatchTest, StatelessRenderNodeUsesNullHandle) {
    RookieRenderOpsC ops{};
    ops.create = nullptr;
    ops.prepare = [](void* handle, const char* type_id, std::uint32_t) -> std::int32_t {
        return handle == nullptr && type_id != nullptr ? 0 : 1;
    };
    ops.render_batch = [](void* handle, RookieRenderBatchC* batch) -> std::int32_t {
        if (handle != nullptr || batch == nullptr || batch->output_count != 1 ||
            batch->outputs == nullptr || batch->outputs[0] == nullptr ||
            batch->outputs[0][0].data == nullptr) {
            return 1;
        }
        batch->outputs[0][0].data[0] = 0x5A;
        return 0;
    };
    PluginRenderNode node("test.render.stateless", 1, ops);
    RenderPrepareContext prepare_context;
    prepare_context.output_desc =
        PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {2, 2}, Timebase{Rational{30, 1}}};
    ASSERT_TRUE(node.prepare(prepare_context).ok());
    RenderBatchContext batch;
    batch.range = FrameRange{0, 1};
    batch.outputs.resize(1);
    const base::Status rendered = node.render_batch(batch);
    ASSERT_TRUE(rendered.ok()) << rendered.message();
    ASSERT_EQ(batch.outputs[0].size(), 1U);
    EXPECT_EQ(batch.outputs[0][0].bytes.front(), 0x5A);
}

TEST(RenderBatchTest, PlanHasRenderStages) {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    Clip clip;
    clip.id = generate_uuid_v7();
    MediaRef media;
    media.path = "in.mp4";
    media.resolution = {16, 16};
    media.pixel_format = PixelFormat::RGBA8Unorm;
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 4};
    clip.timeline_range = FrameRange{0, 4};
    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type_id = "rookie.effect.brightness";
    effect.type_version = 1;
    effect.params.constants["brightness"] = 0.2F;
    clip.effects.push_back(effect);
    track.clips.push_back(clip);
    timeline.tracks.push_back(track);
    OutputSpec spec;
    spec.resolution = {16, 16};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    PlanCompiler compiler;
    auto plan = compiler.compile(timeline, FrameRange{0, 4}, spec);
    ASSERT_TRUE(plan.ok()) << plan.status().message();
    EXPECT_FALSE(plan.value().render_stages.empty());
    EXPECT_FALSE(plan.value().ordered_render_nodes.empty());
}

}  // namespace
}  // namespace rookie::nle
