#include "plugin/task_node.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <vector>

#include "plugin/node_registry.h"
#include "plugin/plugin_loader.h"
#include "plugin/task_host.h"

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

class RecordingTask : public TaskNode {
   public:
    base::Status execute(const TaskExecutionContext& context, TaskArtifact& output) override {
        last_range = context.range;
        last_params = context.params.constants;
        if (context.on_progress) {
            context.on_progress(ProgressState::Running, 1, 2, "step");
            context.on_progress(ProgressState::Completed, 2, 2, "done");
        }
        output.schema = "custom";
        output.bytes = context.inputs.front().bytes;
        return base::Status::success();
    }
    FrameRange last_range{};
    std::map<std::string, ParamValue> last_params{};
};

TEST(TaskNodeTest, RegistryCreatesAndRunsFixtureTask) {
    const std::filesystem::path plugin = find_plugin();
    ASSERT_FALSE(plugin.empty());
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path() /
        ("rookie_task_plugin_" + generate_uuid_v7().to_string());
    std::filesystem::create_directories(directory);
    std::error_code error;
    std::filesystem::copy_file(plugin, directory / plugin.filename(), error);
    ASSERT_FALSE(error);
    auto registry = std::make_shared<NodeRegistry>();
    PluginHost host(registry);
    ASSERT_TRUE(host.load_directories({directory}).ok());
    auto task = registry->create_task("test.task.count_bytes");
    ASSERT_TRUE(task.ok()) << task.status().message();
    TaskExecutionContext context;
    context.type_id = "test.task.count_bytes";
    context.range = FrameRange{0, 1};
    context.inputs.push_back(TaskArtifact{"bytes", {1, 2, 3, 4, 5}});
    TaskArtifact output;
    ASSERT_TRUE(task.value()->execute(context, output).ok());
    ASSERT_EQ(output.bytes.size(), sizeof(std::uint64_t));
    std::uint64_t count = 0;
    for (std::size_t byte = 0; byte < sizeof(std::uint64_t); ++byte) {
        count |= static_cast<std::uint64_t>(output.bytes[byte]) << (byte * 8U);
    }
    EXPECT_EQ(count, 5U);

    auto cancelled_task = registry->create_task("test.task.count_bytes");
    ASSERT_TRUE(cancelled_task.ok());
    cancelled_task.value()->cancel();
    TaskArtifact cancelled_output;
    const base::Status cancelled = cancelled_task.value()->execute(context, cancelled_output);
    EXPECT_FALSE(cancelled.ok());
    EXPECT_EQ(cancelled.code(), base::ErrorCode::kCancelled);
    std::filesystem::remove_all(directory, error);
}

TEST(TaskNodeTest, TaskSchemaAndProgress) {
    auto registry = std::make_shared<NodeRegistry>();
    NodeDescriptor descriptor;
    descriptor.type_id = "test.task.recording";
    descriptor.version = 1;
    descriptor.tier = NodeTier::Processing;
    descriptor.category = "Task";
    descriptor.params = {
        ParamDescriptor{"gain", "Gain", ParamValueType::Float, 0.5F, {}, {}, 0.0, false}};
    ASSERT_TRUE(registry->register_descriptor(descriptor, "test").ok());
    ASSERT_TRUE(registry
                    ->register_task_factory(
                        "test.task.recording", 1,
                        [](const TaskInitializeContext& init) {
                            auto node = std::make_unique<RecordingTask>();
                            EXPECT_EQ(init.type_id, "test.task.recording");
                            EXPECT_EQ(init.version, 1U);
                            EXPECT_FLOAT_EQ(std::get<float>(init.params.constants.at("gain")),
                                            0.5F);
                            return base::Result<std::unique_ptr<TaskNode>>(
                                std::unique_ptr<TaskNode>(std::move(node)));
                        })
                    .ok());
    auto created = registry->create_task("test.task.recording");
    ASSERT_TRUE(created.ok());
    auto* recording = static_cast<RecordingTask*>(created.value().get());
    TaskExecutionContext context;
    context.range = FrameRange{10, 20};
    context.inputs.push_back(TaskArtifact{"raw", {9, 8}});
    std::vector<FrameNumber> progress_frames;
    context.on_progress = [&progress_frames](ProgressState, FrameNumber frame, FrameNumber,
                                             std::string) { progress_frames.push_back(frame); };
    TaskArtifact output;
    ASSERT_TRUE(created.value()->execute(context, output).ok());
    EXPECT_EQ(output.schema, "custom");
    EXPECT_EQ(recording->last_range, (FrameRange{10, 20}));
    EXPECT_EQ(progress_frames, (std::vector<FrameNumber>{1, 2}));
}

}  // namespace
}  // namespace rookie::nle
