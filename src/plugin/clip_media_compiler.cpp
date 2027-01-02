#include <utility>

#include "plugin/clip_plugin.h"

namespace rookie::nle {
namespace {

class MediaClipCompiler final : public ClipCompiler {
   public:
    base::Result<ClipCompileResult> compile(const ClipCompileContext& context) const override {
        ClipCompileResult result;
        ClipGraphNodeSpec source;
        source.id = generate_uuid_v7();
        source.type_id = "rookie.render.clip_source";
        source.type_version = 1;
        source.params = context.clip.source_params;
        source.params.set("source_start",
                          static_cast<std::int64_t>(context.clip.source_range.start));
        source.params.set("source_duration",
                          static_cast<std::int64_t>(context.clip.source_range.duration));
        source.params.set("project_start",
                          static_cast<std::int64_t>(context.clip.timeline_range.start));
        source.params.set("project_duration",
                          static_cast<std::int64_t>(context.clip.timeline_range.duration));
        source.params.set("source_fps_num",
                          static_cast<std::int64_t>(context.clip.source_frame_rate.num));
        source.params.set("source_fps_den",
                          static_cast<std::int64_t>(context.clip.source_frame_rate.den));
        if (const MediaRef* media = context.clip.media_source()) {
            source.params.set("media_path", media->path);
        }
        source.active_range = context.clip.timeline_range;

        ClipGraphNodeSpec decoder;
        decoder.id = generate_uuid_v7();
        decoder.type_id = "rookie.render.decoder";
        decoder.type_version = 1;
        decoder.inputs.push_back(ResourceSlot{source.id, 0});
        decoder.params.set("speed_num", static_cast<std::int64_t>(context.clip.speed.num));
        decoder.params.set("speed_den", static_cast<std::int64_t>(context.clip.speed.den));
        decoder.active_range = context.clip.timeline_range;
        const NodeId decoder_id = decoder.id;

        result.nodes.push_back(std::move(source));
        result.nodes.push_back(std::move(decoder));
        result.root = ResourceSlot{decoder_id, 0};
        return result;
    }
};

class NestedClipCompiler final : public ClipCompiler {
   public:
    base::Result<ClipCompileResult> compile(const ClipCompileContext& context) const override {
        const NestedTimeline* nested = context.clip.nested_source();
        if (nested == nullptr) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "nested clip has no nested timeline source");
        }
        if (!context.compile_nested) {
            return base::Status::error(base::ErrorCode::kNotSupported,
                                       "nested timeline compiler callback is unavailable");
        }
        auto root = context.compile_nested(nested->inner, context.project_range, context.mapper);
        if (!root.ok()) {
            return root.status();
        }
        ClipCompileResult result;
        result.root = root.value();
        return result;
    }
};

}  // namespace

std::unique_ptr<ClipCompiler> make_media_clip_compiler() {
    return std::make_unique<MediaClipCompiler>();
}

std::unique_ptr<ClipCompiler> make_nested_clip_compiler() {
    return std::make_unique<NestedClipCompiler>();
}

}  // namespace rookie::nle
