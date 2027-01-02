#include "plugin/plugin_loader.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "algorithm/algorithm_registry.h"
#include "media/video_encoder.h"
#include "nle/commands.h"
#include "nle/nle.h"
#include "plugin/builtins.h"
#include "plugin/node_registry.h"

namespace rookie::nle {
namespace {

std::filesystem::path find_test_plugin() {
    const std::filesystem::path root = std::filesystem::current_path();
    std::error_code error;
    if (std::filesystem::exists(root / "build", error)) {
        for (std::filesystem::recursive_directory_iterator iterator(
                 root / "build", std::filesystem::directory_options::skip_permission_denied, error),
             end;
             !error && iterator != end; iterator.increment(error)) {
            if (iterator->is_regular_file(error) && !error &&
                iterator->path().filename() == "librookie_nle_test_plugin.so") {
                return iterator->path();
            }
        }
    }
    return {};
}

struct TempPluginDir {
    std::filesystem::path directory{};
    explicit TempPluginDir(const std::filesystem::path& source) {
        directory = std::filesystem::temp_directory_path() /
                    ("rookie_plugin_dir_" + generate_uuid_v7().to_string());
        std::filesystem::create_directories(directory);
        std::error_code error;
        std::filesystem::copy_file(source, directory / source.filename(), error);
    }
    ~TempPluginDir() {
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }
};

bool has_catalog_type(const std::vector<NodeCatalogEntry>& catalog, const std::string& type) {
    for (const NodeCatalogEntry& entry : catalog) {
        if (entry.type == type) {
            return true;
        }
    }
    return false;
}

TEST(PluginLoaderTest, LoadsFixturePluginAndRegistersDescriptor) {
    const std::filesystem::path plugin = find_test_plugin();
    ASSERT_FALSE(plugin.empty());
    TempPluginDir directory(plugin);
    auto registry = std::make_shared<NodeRegistry>();
    PluginHost host(registry);
    ASSERT_TRUE(host.load_directories({directory.directory}).ok());
    auto descriptor = registry->descriptor("test.render.passthrough");
    ASSERT_TRUE(descriptor.ok()) << descriptor.status().message();
    EXPECT_EQ(descriptor.value().tier, NodeTier::Render);
    ASSERT_EQ(descriptor.value().inputs.size(), 1U);
    ASSERT_EQ(descriptor.value().params.size(), 1U);
    EXPECT_FLOAT_EQ(std::get<float>(descriptor.value().params.front().default_value), 0.5F);
}

TEST(PluginLoaderTest, ValidatesManifestAbiVersion) {
    RookiePluginManifest manifest = {};
    manifest.struct_size = sizeof(manifest);
    manifest.abi_version = ROOKIE_PLUGIN_ABI_VERSION + 1;
    manifest.plugin_id = "bad.abi";
    const base::Status status = validate_plugin_manifest(manifest);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), base::ErrorCode::kNotSupported);
}

TEST(PluginLoaderTest, ValidatesManifestEntryTablesAndRequiredCallbacks) {
    RookiePluginManifest manifest = {};
    manifest.struct_size = sizeof(manifest);
    manifest.abi_version = ROOKIE_PLUGIN_ABI_VERSION;
    manifest.plugin_id = "bad.entries";

    RookieRenderEntryC render{};
    render.type_id = "bad.render";
    render.type_version = 1;
    manifest.render_entries = &render;
    manifest.render_count = 1;
    auto status = validate_plugin_manifest(manifest);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);

    manifest.render_entries = nullptr;
    manifest.render_count = 0;
    RookieTaskEntryC task{};
    task.type_id = "bad.task";
    task.type_version = 1;
    manifest.task_entries = &task;
    manifest.task_count = 1;
    status = validate_plugin_manifest(manifest);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);

    RookieSocketDescC socket{};
    socket.name = "In";
    socket.type = 999;
    RookieNodeDescC node{};
    node.type_id = "bad.tier";
    node.type_version = 1;
    node.tier = 999;
    node.inputs = &socket;
    node.input_count = 1;
    manifest.task_entries = nullptr;
    manifest.task_count = 0;
    manifest.nodes = &node;
    manifest.node_count = 1;
    status = validate_plugin_manifest(manifest);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), base::ErrorCode::kInvalidArgument);
}

TEST(PluginLoaderTest, RejectsDuplicateTypeFromTwoPlugins) {
    const std::filesystem::path plugin = find_test_plugin();
    ASSERT_FALSE(plugin.empty());
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("rookie_plugin_duplicate_" + generate_uuid_v7().to_string());
    std::filesystem::create_directories(directory);
    const auto copy_a = directory / "a" / plugin.filename();
    const auto copy_b = directory / "b" / plugin.filename();
    std::filesystem::create_directories(copy_a.parent_path());
    std::filesystem::create_directories(copy_b.parent_path());
    std::error_code error;
    std::filesystem::copy_file(plugin, copy_a, error);
    ASSERT_FALSE(error);
    std::filesystem::copy_file(plugin, copy_b, error);
    ASSERT_FALSE(error);
    auto registry = std::make_shared<NodeRegistry>();
    PluginHost host(registry);
    ASSERT_TRUE(host.load_file(copy_a).ok());
    const base::Status second = host.load_file(copy_b);
    EXPECT_FALSE(second.ok());
    EXPECT_EQ(second.code(), base::ErrorCode::kAlreadyExists);
    EXPECT_EQ(host.diagnostics().size(), 1U);
    EXPECT_EQ(host.diagnostics().front().code, "already_exists");
    std::filesystem::remove_all(directory, error);
}

TEST(PluginLoaderTest, SessionOpenLoadsPluginDirs) {
    const std::filesystem::path plugin = find_test_plugin();
    ASSERT_FALSE(plugin.empty());
    TempPluginDir directory(plugin);
    SessionOptions options;
    options.plugin_dirs = {directory.directory};
    auto opened = NleSession::open(options);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    EXPECT_TRUE(has_catalog_type(session->edit().node_catalog(), "test.render.passthrough"));
    EXPECT_TRUE(session->edit().plugin_diagnostics().empty());
}

TEST(PluginLoaderTest, DestroyingSessionUnloadsPluginAndAllowsReopen) {
    const std::filesystem::path plugin = find_test_plugin();
    ASSERT_FALSE(plugin.empty());
    TempPluginDir directory(plugin);
    SessionOptions options;
    options.plugin_dirs = {directory.directory};
    for (int round = 0; round < 2; ++round) {
        auto opened = NleSession::open(options);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        auto session = std::move(opened).value();
        EXPECT_TRUE(has_catalog_type(session->edit().node_catalog(), "test.render.passthrough"));
    }
}

void write_generic_test_video(const std::filesystem::path& path) {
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
bool wait_generic(NleSession& session, Predicate predicate,
                  std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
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

}  // namespace
}  // namespace rookie::nle

namespace rookie::nle {

TEST(PluginLoaderTest, BuiltinCatalogsAreRegisteredInNodeRegistry) {
    auto registry = std::make_shared<NodeRegistry>();
    register_builtin_nodes(*registry);
    for (const EffectDescriptor& effect : effect_catalog()) {
        ASSERT_FALSE(effect.type_id.empty());
        auto descriptor = registry->descriptor(effect.type_id, effect.type_version);
        ASSERT_TRUE(descriptor.ok()) << effect.type_id;
        EXPECT_EQ(descriptor.value().category, "Effect");
    }
    for (const TransitionDescriptor& transition : transition_catalog()) {
        ASSERT_FALSE(transition.type_id.empty());
        auto descriptor = registry->descriptor(transition.type_id, transition.type_version);
        ASSERT_TRUE(descriptor.ok()) << transition.type_id;
        EXPECT_EQ(descriptor.value().category, "Transition");
    }
    for (const NodeCatalogEntry& entry : builtin_catalog_snapshot()) {
        auto descriptor = registry->descriptor(entry.type, entry.type_version);
        ASSERT_TRUE(descriptor.ok()) << entry.type;
    }
}

TEST(PluginLoaderTest, PluginEffectAppearsInEffectCatalogWithTypeId) {
    const std::filesystem::path plugin = find_test_plugin();
    ASSERT_FALSE(plugin.empty());
    TempPluginDir directory(plugin);
    SessionOptions options;
    options.plugin_dirs = {directory.directory};
    auto opened = NleSession::open(options);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    bool found = false;
    for (const EffectDescriptor& descriptor : session->edit().effect_catalog()) {
        if (descriptor.type_id == "test.effect.tint") {
            found = true;
            EXPECT_EQ(descriptor.type_version, 2U);
            EXPECT_EQ(descriptor.name, "Test Tint");
            EXPECT_TRUE(descriptor.available);
        }
    }
    EXPECT_TRUE(found);
}

TEST(PluginLoaderTest, EffectSnapshotPreservesTypeIdAndVersion) {
    auto opened = NleSession::open(SessionOptions{});
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    AddTrackCommand video_command;
    video_command.kind = TrackKind::Video;
    video_command.name = "V1";
    auto video_result = session->edit().submit(video_command);
    ASSERT_TRUE(video_result.ok()) << video_result.status().message();
    AddTrackCommand effect_track_command;
    effect_track_command.kind = TrackKind::Effect;
    effect_track_command.parent = video_result.value().affected.front();
    effect_track_command.effect_type = EffectType::Brightness;
    effect_track_command.name = "FX";
    auto effect_result = session->edit().submit(effect_track_command);
    ASSERT_TRUE(effect_result.ok()) << effect_result.status().message();
    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
    ASSERT_EQ(snapshot.value().tracks.size(), 2U);
    const TrackSnapshot* effect_track = nullptr;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.kind == TrackKind::Effect) {
            effect_track = &track;
        }
    }
    ASSERT_NE(effect_track, nullptr);
    ASSERT_EQ(effect_track->effects.size(), 1U);
    const EffectSnapshot& effect = effect_track->effects.front();
    EXPECT_EQ(effect.type_id, "rookie.effect.brightness");
    EXPECT_EQ(effect.type_version, 1U);
    const auto transition =
        make_default_transition(TransKind::CrossDissolve, TransitionId{}, Boundary::Out, 4);
    ASSERT_TRUE(transition.ok()) << transition.status().message();
    EXPECT_EQ(transition.value().type_id, "rookie.transition.cross_dissolve");
    EXPECT_EQ(transition.value().type_version, 1U);
}

TEST(PluginLoaderTest, GenericCommandsResolveRegistryDescriptors) {
    const std::filesystem::path plugin = find_test_plugin();
    ASSERT_FALSE(plugin.empty());
    TempPluginDir directory(plugin);
    const std::filesystem::path video_dir =
        std::filesystem::temp_directory_path() /
        ("rookie_generic_video_" + generate_uuid_v7().to_string());
    std::filesystem::create_directories(video_dir);
    const std::filesystem::path video_path = video_dir / "generic.mp4";
    write_generic_test_video(video_path);

    SessionOptions options;
    options.plugin_dirs = {directory.directory};
    auto opened = NleSession::open(options);
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    auto session = std::move(opened).value();
    ASSERT_TRUE(session->media().import_media({video_path}).ok());
    MediaId media_id{};
    ASSERT_TRUE(wait_generic(*session, [&]() {
        auto assets = session->media().assets();
        if (!assets.ok() || assets.value().empty()) {
            return false;
        }
        media_id = assets.value().front().id;
        return true;
    }));

    AddTrackCommand video_command;
    video_command.kind = TrackKind::Video;
    video_command.name = "V1";
    auto video_result = session->edit().submit(video_command);
    ASSERT_TRUE(video_result.ok()) << video_result.status().message();
    const TrackId video_track{video_result.value().affected.front()};

    InsertClipCommand insert;
    insert.track = video_track;
    insert.media = media_id;
    insert.timeline_range = FrameRange{0, 4};
    insert.source_range = FrameRange{0, 4};
    insert.link_audio = false;
    auto inserted = session->edit().submit(insert);
    ASSERT_TRUE(inserted.ok()) << inserted.status().message();
    const ClipId clip{inserted.value().affected.front()};

    AddModifierCommand add_modifier;
    add_modifier.clip = clip;
    add_modifier.type_id = "test.effect.tint";
    add_modifier.params["amount"] = 0.25F;
    auto modifier_result = session->edit().submit(add_modifier);
    ASSERT_TRUE(modifier_result.ok()) << modifier_result.status().message();

    AddTransitionNodeCommand add_transition;
    add_transition.clip = clip;
    add_transition.boundary = Boundary::Out;
    add_transition.type_id = "rookie.transition.cross_dissolve";
    add_transition.duration = 2;
    auto transition_result = session->edit().submit(add_transition);
    ASSERT_TRUE(transition_result.ok()) << transition_result.status().message();

    AddTransitionNodeCommand bad_transition = add_transition;
    bad_transition.type_id = "rookie.effect.brightness";
    auto bad_transition_result = session->edit().submit(bad_transition);
    EXPECT_FALSE(bad_transition_result.ok());

    AddModifierCommand unknown_modifier;
    unknown_modifier.clip = clip;
    unknown_modifier.type_id = "vendor.missing.effect";
    EXPECT_FALSE(session->edit().submit(unknown_modifier).ok());

    AddTrackCommand effect_track_command;
    effect_track_command.kind = TrackKind::Effect;
    effect_track_command.name = "FX";
    effect_track_command.parent = video_track;
    effect_track_command.effect_type = EffectType::Brightness;
    auto effect_track_result = session->edit().submit(effect_track_command);
    ASSERT_TRUE(effect_track_result.ok()) << effect_track_result.status().message();
    const TrackId effect_track{effect_track_result.value().affected.front()};
    AddTrackModifierCommand add_track_modifier;
    add_track_modifier.track = effect_track;
    add_track_modifier.type_id = "test.render.passthrough";
    add_track_modifier.params["amount"] = 0.5F;
    auto track_modifier_result = session->edit().submit(add_track_modifier);
    ASSERT_TRUE(track_modifier_result.ok()) << track_modifier_result.status().message();

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
    const TrackSnapshot* video_snapshot = nullptr;
    const TrackSnapshot* effect_snapshot = nullptr;
    for (const TrackSnapshot& track : snapshot.value().tracks) {
        if (track.kind == TrackKind::Video) {
            video_snapshot = &track;
        } else if (track.kind == TrackKind::Effect) {
            effect_snapshot = &track;
        }
    }
    ASSERT_NE(video_snapshot, nullptr);
    ASSERT_EQ(video_snapshot->clips.size(), 1U);
    const ClipSnapshot& clip_snapshot = video_snapshot->clips.front();
    ASSERT_EQ(clip_snapshot.effects.size(), 1U);
    EXPECT_EQ(clip_snapshot.effects[0].type_id, "test.effect.tint");
    EXPECT_EQ(clip_snapshot.effects[0].type_version, 2U);
    EXPECT_EQ(clip_snapshot.effects[0].display_name, "Test Tint");
    EXPECT_FLOAT_EQ(std::get<float>(clip_snapshot.effects[0].params.constants.at("amount")), 0.25F);
    ASSERT_EQ(clip_snapshot.modifiers.size(), 1U);
    EXPECT_FALSE(clip_snapshot.modifiers[0].node_group_id.empty());
    EXPECT_EQ(clip_snapshot.modifiers[0].name, "Test Tint");
    ASSERT_EQ(clip_snapshot.transitions.size(), 1U);
    EXPECT_EQ(clip_snapshot.transitions[0].type_id, "rookie.transition.cross_dissolve");
    ASSERT_NE(effect_snapshot, nullptr);
    ASSERT_EQ(effect_snapshot->effects.size(), 2U);
    EXPECT_EQ(effect_snapshot->effects[1].type_id, "test.render.passthrough");
    EXPECT_EQ(effect_snapshot->effects[1].type_version, 1U);

    std::error_code error;
    std::filesystem::remove_all(video_dir, error);
}

TEST(PluginLoaderTest, MissingPluginOnReopenReportsDiagnosticsAndFrameError) {
    const std::filesystem::path plugin = find_test_plugin();
    ASSERT_FALSE(plugin.empty());
    TempPluginDir directory(plugin);
    const std::filesystem::path work_dir =
        std::filesystem::temp_directory_path() /
        ("rookie_plugin_project_" + generate_uuid_v7().to_string());
    std::filesystem::create_directories(work_dir);
    const std::filesystem::path video_path = work_dir / "input.mp4";
    write_generic_test_video(video_path);
    const std::filesystem::path project_path = work_dir / "project.rookie";

    SessionOptions options;
    options.project_path = project_path;
    options.plugin_dirs = {directory.directory};
    {
        auto opened = NleSession::open(options);
        ASSERT_TRUE(opened.ok()) << opened.status().message();
        auto session = std::move(opened).value();
        ASSERT_TRUE(session->media().import_media({video_path}).ok());
        MediaId media_id{};
        ASSERT_TRUE(wait_generic(*session, [&]() {
            auto assets = session->media().assets();
            if (!assets.ok() || assets.value().empty()) {
                return false;
            }
            media_id = assets.value().front().id;
            return true;
        }));
        AddTrackCommand video_command;
        video_command.kind = TrackKind::Video;
        video_command.name = "V1";
        auto track_result = session->edit().submit(video_command);
        ASSERT_TRUE(track_result.ok()) << track_result.status().message();
        const TrackId video_track{track_result.value().affected.front()};
        InsertClipCommand insert;
        insert.track = video_track;
        insert.media = media_id;
        insert.timeline_range = FrameRange{0, 2};
        insert.source_range = FrameRange{0, 2};
        insert.link_audio = false;
        auto clip_result = session->edit().submit(insert);
        ASSERT_TRUE(clip_result.ok()) << clip_result.status().message();
        AddModifierCommand modifier;
        modifier.clip = ClipId{clip_result.value().affected.front()};
        modifier.type_id = "test.render.invert";
        ASSERT_TRUE(session->edit().submit(modifier).ok());
        bool saved = false;
        auto subscription = session->events().subscribe({}, [&saved](const Event& event) {
            if (event.kind == EventKind::ProjectSaved) {
                saved = true;
            }
        });
        ASSERT_TRUE(session->project().save().ok());
        ASSERT_TRUE(wait_generic(*session, [&]() { return saved; }));
        (void)subscription;
        ASSERT_TRUE(session->project().close().ok());
    }

    std::error_code error;
    std::filesystem::remove_all(directory.directory, error);
    auto reopened = NleSession::open(options);
    ASSERT_TRUE(reopened.ok()) << reopened.status().message();
    auto session = std::move(reopened).value();
    EXPECT_FALSE(session->edit().plugin_diagnostics().empty());
    auto frame = session->timeline().pipeline(0);
    ASSERT_FALSE(frame.ok());
    EXPECT_NE(frame.status().message().find("test.render.invert"), std::string::npos);
    std::filesystem::remove_all(work_dir, error);
}

}  // namespace rookie::nle
