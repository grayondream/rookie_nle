#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "error/result.h"
#include "media/keyframe_index.h"
#include "nle/types.h"
#include "persist/timeline_store.h"

struct sqlite3;

namespace rookie::nle {

struct SqliteApi;

struct RecoveryPoint {
    std::int64_t id{0};
    TimelineVersion version{0};
    std::vector<std::uint8_t> payload{};
    std::int64_t created_at{0};
};

struct StoredProjectInfo {
    UUID128 project_id{};
    TimelineId timeline_id{};
    std::string name{};
    Rational frame_rate{30, 1};
    Resolution resolution{1920, 1080};
    int audio_sample_rate{48000};

    bool operator==(const StoredProjectInfo&) const noexcept = default;
};

struct StoredMediaAsset {
    UUID128 id{};
    MediaRef media{};
    std::string display_name{};
    MediaType type{MediaType::Video};
    Rational frame_rate{30, 1};
    FrameNumber duration{0};
    int sample_rate{0};
    bool offline{false};
    ProxyMode proxy_mode{ProxyMode::Original};
    std::vector<MediaTagSnapshot> tags{};
    bool ai_generated{false};
    std::vector<SemanticSegmentSnapshot> segments{};
    MediaSemanticIndexSnapshot semantic_index{};
    std::string thumbnail_path{};

    bool operator==(const StoredMediaAsset&) const noexcept = default;
};

class SqliteStore : public TimelineStore {
public:
    static base::Result<std::unique_ptr<SqliteStore>> open(const std::filesystem::path& path);
    static base::Result<std::unique_ptr<SqliteStore>> open_raw_for_tests(
        const std::filesystem::path& path);

    ~SqliteStore() override;

    base::Status save_snapshot(const Timeline& timeline) override;
    base::Status save_recovery_point(const Timeline& timeline) override;

    [[nodiscard]] base::Result<std::shared_ptr<Timeline>> load_snapshot(
        const TimelineId& timeline_id) const;
    [[nodiscard]] base::Result<std::vector<RecoveryPoint>> load_recovery_points(
        const TimelineId& timeline_id) const;
    base::Status prune_recovery_points(const TimelineId& timeline_id, std::size_t keep = 50);

    base::Status save_media_keyframes(const std::string& media_id, const KeyframeIndex& index);
    [[nodiscard]] base::Result<KeyframeIndex> load_media_keyframes(
        const std::string& media_id) const;

    base::Status save_project_info(const StoredProjectInfo& info);
    base::Status save_media_assets(const std::vector<StoredMediaAsset>& assets);
    base::Status save_project_bundle(const StoredProjectInfo& info,
                                     const std::vector<StoredMediaAsset>& assets,
                                     const Timeline& timeline);
    [[nodiscard]] base::Result<std::optional<StoredProjectInfo>> load_project_info() const;
    [[nodiscard]] base::Result<std::vector<StoredMediaAsset>> load_media_assets() const;

    base::Status backup_to(const std::filesystem::path& destination) const;
    [[nodiscard]] base::Result<std::string> journal_mode() const;

    base::Status execute_for_tests(const std::string& sql);

private:
    SqliteStore() = default;
    base::Status initialize_schema();
    base::Status exec_locked(const std::string& sql) const;
    base::Status prune_locked(const TimelineId& timeline_id, std::size_t keep);

    const SqliteApi* api_{nullptr};
    ::sqlite3* db_{nullptr};
    std::filesystem::path path_{};
    std::string journal_mode_{};
    mutable std::mutex mutex_{};
};

}  // namespace rookie::nle
