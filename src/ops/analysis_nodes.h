#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "algorithm/motion_tracker.h"
#include "media/video_codec.h"
#include "ops/operation.h"

namespace rookie::nle {

class MotionTrackNode : public OperationNode {
public:
    MotionTrackNode(NodeId id, std::filesystem::path media_path, FrameRange range,
                    VideoDecodeOptions decode_options = {},
                    std::string output_key = "track");

    std::string_view type_name() const noexcept override {
        return "motion_track";
    }
    OperationNodeDescriptor descriptor() const override {
        OperationNodeDescriptor result;
        result.stable_type = "motion_track";
        result.inputs = {{"media", "video"}};
        result.outputs = {{"track", "track_data"}};
        result.resources = operation_resources(
            {OperationResource::Cpu, OperationResource::Decoder, OperationResource::Io});
        result.range_analysis = true;
        result.stateful = true;
        return result;
    }
    base::Status execute(OperationContext& context) override;

private:
    std::filesystem::path media_path_;
    FrameRange range_;
    VideoDecodeOptions decode_options_;
    std::string output_key_;
};

}  // namespace rookie::nle
