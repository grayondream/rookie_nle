#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "error/result.h"
#include "media/keyframe_index.h"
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
