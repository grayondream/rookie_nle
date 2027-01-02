#include "plugin/plugin_loader.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "nle/nle.h"
#include "algorithm/algorithm_registry.h"
#include "plugin/builtins.h"
#include "plugin/node_registry.h"
#include "nle/commands.h"

namespace rookie::nle {
namespace {

std::filesystem::path find_test_plugin() {
    const std::filesystem::path root = std::filesystem::current_path();
    std::error_code error;
    if (std::filesystem::exists(root / "build", error)) {
        for (std::filesystem::recursive_directory_iterator iterator(
                 root / "build", std::filesystem::directory_options::skip_permission_denied,
                 error),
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
    EXPECT_TRUE(has_catalog_type(session->edit().node_catalog(),
                                 "test.render.passthrough"));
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
        EXPECT_TRUE(has_catalog_type(session->edit().node_catalog(),
                                     "test.render.passthrough"));
    }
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
    const auto transition = make_default_transition(TransKind::CrossDissolve, TransitionId{},
                                                    Boundary::Out, 4);
    ASSERT_TRUE(transition.ok()) << transition.status().message();
    EXPECT_EQ(transition.value().type_id, "rookie.transition.cross_dissolve");
    EXPECT_EQ(transition.value().type_version, 1U);
}

}  // namespace rookie::nle
