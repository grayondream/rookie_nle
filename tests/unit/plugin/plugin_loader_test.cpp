#include "plugin/plugin_loader.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "nle/nle.h"
#include "plugin/node_registry.h"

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
