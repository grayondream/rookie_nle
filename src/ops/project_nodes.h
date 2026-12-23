#pragma once

#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

#include "media/media_validation.h"
#include "ops/operation.h"
#include "persist/sqlite_store.h"

namespace rookie::nle {

class ProjectPersistNode : public OperationNode {
public:
    ProjectPersistNode(NodeId id, std::shared_ptr<SqliteStore> store, Timeline timeline,
                       StoredProjectInfo info, std::vector<StoredMediaAsset> assets);

    std::string_view type_name() const noexcept override {
        return "project_persist";
    }
    OperationNodeDescriptor descriptor() const override {
        OperationNodeDescriptor result;
        result.stable_type = "project_persist";
        result.inputs = {{"snapshot", "project_snapshot"}};
        result.resources = operation_resources({OperationResource::Io});
        result.stateful = true;
        return result;
    }
    base::Status execute(OperationContext& context) override;

private:
    std::shared_ptr<SqliteStore> store_;
    Timeline timeline_;
    StoredProjectInfo info_;
    std::vector<StoredMediaAsset> assets_;
};

struct MediaProbeResult {
    bool attempted{false};
    base::Status status{};
    StoredMediaAsset asset{};
};

class MediaProbeNode : public OperationNode {
public:
    MediaProbeNode(NodeId id, UUID128 media_id, std::filesystem::path path,
                   std::filesystem::path project_dir,
                   std::shared_ptr<MediaProbeResult> result);

    std::string_view type_name() const noexcept override {
        return "media_probe";
    }
    OperationNodeDescriptor descriptor() const override {
        OperationNodeDescriptor result;
        result.stable_type = "media_probe";
        result.inputs = {{"path", "media_path"}};
        result.outputs = {{"asset", "media_asset"}};
        result.resources = operation_resources({OperationResource::Io, OperationResource::Decoder});
        result.stateful = true;
        return result;
    }
    base::Status execute(OperationContext& context) override;

private:
    UUID128 media_id_;
    std::filesystem::path path_;
    std::filesystem::path project_dir_;
    std::shared_ptr<MediaProbeResult> result_;
};

}  // namespace rookie::nle
