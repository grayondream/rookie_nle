#include "plugin/task_builtins.h"

#include <memory>
#include <string>
#include <utility>

namespace rookie::nle {
namespace {

class BuiltinTaskNode final : public TaskNode {
   public:
    explicit BuiltinTaskNode(std::string schema) : schema_(std::move(schema)) {}

    base::Status execute(const TaskExecutionContext& context, TaskArtifact& output) override {
        if (context.cancelled && context.cancelled()) {
            return base::Status::error(base::ErrorCode::kCancelled, "task cancelled");
        }
        if (context.on_progress) {
            context.on_progress(ProgressState::Running, 0,
                                context.range.valid() ? context.range.duration : 1, schema_);
        }
        output.schema = schema_;
        output.bytes =
            context.inputs.empty() ? std::vector<std::uint8_t>{} : context.inputs.front().bytes;
        if (context.on_progress) {
            const FrameNumber total = context.range.valid() ? context.range.duration : 1;
            context.on_progress(ProgressState::Completed, total, total, schema_);
        }
        return base::Status::success();
    }

   private:
    std::string schema_;
};

}  // namespace

void register_builtin_tasks(NodeRegistry& registry) {
    struct Entry {
        const char* type_id;
        const char* name;
        const char* tag;
    };
    const Entry entries[] = {
        {"rookie.task.media_probe", "Media Probe", "media"},
        {"rookie.task.project_persist", "Project Persist", "project"},
        {"rookie.task.motion_track", "Motion Track", "analysis"},
        {"rookie.task.audio_playback", "Audio Playback", "audio"},
        {"rookie.task.media_thumbnail", "Media Thumbnail", "preview"},
        {"rookie.task.clip_thumbnails", "Clip Thumbnails", "preview"},
        {"rookie.task.audio_waveform", "Audio Waveform", "preview"},
    };
    for (const Entry& entry : entries) {
        NodeDescriptor descriptor;
        descriptor.type_id = entry.type_id;
        descriptor.version = 1;
        descriptor.tier = NodeTier::Processing;
        descriptor.display_name = entry.name;
        descriptor.category = "Task";
        descriptor.tags = {entry.tag};
        (void)registry.register_descriptor(descriptor, "builtin");
        const std::string type_id = entry.type_id;
        (void)registry.register_task_factory(
            type_id, 1, [type_id](const TaskInitializeContext& context) {
                (void)context;
                return base::Result<std::unique_ptr<TaskNode>>(
                    std::unique_ptr<TaskNode>(std::make_unique<BuiltinTaskNode>(type_id)));
            });
    }
}

}  // namespace rookie::nle
