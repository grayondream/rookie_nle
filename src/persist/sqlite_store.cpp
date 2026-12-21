#include "persist/sqlite_store.h"

#include <chrono>
#include <cstring>
#include <limits>
#include <system_error>

#include "persist/migration.h"
#include "persist/sqlite_api.h"
#include "persist/timeline_serializer.h"

struct sqlite3;
struct sqlite3_stmt;

namespace rookie::nle {
namespace {

constexpr int kSqliteRow = 100;
constexpr int kSqliteDone = 101;
constexpr int kOpenReadWrite = 0x00000002;
constexpr int kOpenCreate = 0x00000004;
constexpr int kOpenFullMutex = 0x00010000;

const char* kSchemaSql = R"SQL(
CREATE TABLE IF NOT EXISTS timeline_snapshots (
    timeline_id TEXT PRIMARY KEY,
    version     INTEGER NOT NULL,
    payload     BLOB    NOT NULL,
    updated_at  INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS recovery_points (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    timeline_id TEXT    NOT NULL,
    version     INTEGER NOT NULL,
    payload     BLOB    NOT NULL,
    created_at  INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS media_keyframes (
    media_id    TEXT    NOT NULL,
    frame       INTEGER NOT NULL,
    byte_offset INTEGER NOT NULL,
    PRIMARY KEY (media_id, frame)
);
)SQL";

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

class Statement {
public:
    Statement(const SqliteApi* api, ::sqlite3* db, const char* sql)
        : api_(api), db_(db) {
        if (api_->prepare_v2(db_, sql, -1, &statement_, nullptr) != 0) {
            statement_ = nullptr;
        }
    }
    ~Statement() {
        if (statement_ != nullptr) {
            api_->finalize(statement_);
        }
    }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    [[nodiscard]] bool valid() const noexcept {
        return statement_ != nullptr;
    }
    [[nodiscard]] ::sqlite3_stmt* get() const noexcept {
        return statement_;
    }
    [[nodiscard]] base::Status error(const char* action) const {
        const char* message = api_->errmsg(db_);
        return base::Status::errorf(base::ErrorCode::kIoError, "{}: {}", action,
                                    message != nullptr ? message : "sqlite error");
    }

private:
    const SqliteApi* api_{nullptr};
    ::sqlite3* db_{nullptr};
    ::sqlite3_stmt* statement_{nullptr};
};

base::Status bind_text(const SqliteApi* api, ::sqlite3_stmt* statement, int index,
                       const std::string& value) {
    if (api->bind_text(statement, index, value.c_str(), static_cast<int>(value.size()),
                       nullptr) != 0) {
        return base::Status::error(base::ErrorCode::kIoError, "sqlite bind_text failed");
    }
    return base::Status::success();
}

base::Status bind_blob(const SqliteApi* api, ::sqlite3_stmt* statement, int index,
                       const std::vector<std::uint8_t>& value) {
    if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return base::Status::error(base::ErrorCode::kOutOfRange, "sqlite blob is too large");
    }
    if (api->bind_blob(statement, index, value.data(), static_cast<int>(value.size()),
                       nullptr) != 0) {
        return base::Status::error(base::ErrorCode::kIoError, "sqlite bind_blob failed");
    }
    return base::Status::success();
}

std::vector<std::uint8_t> column_blob_bytes(const SqliteApi* api, ::sqlite3_stmt* statement,
                                            int column) {
    const int size = api->column_bytes(statement, column);
    const void* pointer = api->column_blob(statement, column);
    if (size <= 0 || pointer == nullptr) {
        return {};
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    std::memcpy(bytes.data(), pointer, static_cast<std::size_t>(size));
    return bytes;
}

}  // namespace

SqliteStore::~SqliteStore() {
    if (api_ != nullptr && db_ != nullptr) {
        api_->close(db_);
        db_ = nullptr;
    }
}

base::Status SqliteStore::exec_locked(const std::string& sql) const {
    char* error_message = nullptr;
    const int result = api_->exec(db_, sql.c_str(), nullptr, nullptr, &error_message);
    if (result != 0) {
        std::string message = error_message != nullptr ? error_message : "sqlite exec failed";
        if (error_message != nullptr) {
            api_->free_memory(error_message);
        }
        return base::Status::errorf(base::ErrorCode::kIoError, "{}", message);
    }
    return base::Status::success();
}

base::Result<std::unique_ptr<SqliteStore>> SqliteStore::open(const std::filesystem::path& path) {
    auto api_result = sqlite_api();
    if (!api_result.ok()) {
        return api_result.status();
    }
    const SqliteApi* api = api_result.value();
    ::sqlite3* db = nullptr;
    const std::string path_string = path.string();
    const int open_result = api->open_v2(path_string.c_str(), &db,
                                         kOpenReadWrite | kOpenCreate | kOpenFullMutex,
                                         nullptr);
    if (open_result != 0 || db == nullptr) {
        const char* message = db != nullptr ? api->errmsg(db) : "sqlite open failed";
        std::string error_text = message != nullptr ? message : "sqlite open failed";
        if (db != nullptr) {
            api->close(db);
        }
        return base::Status::errorf(base::ErrorCode::kIoError,
                                    "failed to open sqlite database '{}': {}", path_string,
                                    error_text);
    }
    std::unique_ptr<SqliteStore> store(new SqliteStore());
    store->api_ = api;
    store->db_ = db;
    store->path_ = path;

    for (const char* pragma : {"PRAGMA journal_mode=WAL;", "PRAGMA synchronous=NORMAL;",
                               "PRAGMA busy_timeout=5000;", "PRAGMA cache_size=-64000;"}) {
        const base::Status status = store->exec_locked(pragma);
        if (!status.ok()) {
            return status;
        }
    }

    int schema_version = 0;
    {
        Statement statement(api, db, "PRAGMA user_version;");
        if (!statement.valid()) {
            return statement.error("read schema version");
        }
        if (api->step(statement.get()) == kSqliteRow) {
            schema_version = static_cast<int>(api->column_int64(statement.get(), 0));
        }
    }
    if (schema_version > kCurrentSchemaVersion) {
        return base::Status::errorf(
            base::ErrorCode::kNotSupported,
            "database schema version {} is newer than supported version {}", schema_version,
            kCurrentSchemaVersion);
    }
    if (schema_version < kCurrentSchemaVersion) {
        std::error_code error;
        if (std::filesystem::exists(path, error) && !error) {
            const auto backup = path.string() + ".bak";
            std::filesystem::copy_file(
                path, backup, std::filesystem::copy_options::overwrite_existing, error);
            if (error) {
                return base::Status::errorf(base::ErrorCode::kIoError,
                                            "failed to backup database before migration: {}",
                                            error.message());
            }
        }
        const base::Status status = store->initialize_schema();
        if (!status.ok()) {
            return status;
        }
    } else {
        const base::Status status = store->initialize_schema();
        if (!status.ok()) {
            return status;
        }
    }

    {
        Statement statement(api, db, "PRAGMA journal_mode;");
        if (statement.valid() && api->step(statement.get()) == kSqliteRow) {
            const unsigned char* text = api->column_text(statement.get(), 0);
            if (text != nullptr) {
                std::string mode;
                for (const unsigned char* cursor = text; *cursor != 0; ++cursor) {
                    mode.push_back(static_cast<char>(*cursor));
                }
                store->journal_mode_ = std::move(mode);
            }
        }
    }
    return store;
}

base::Result<std::unique_ptr<SqliteStore>> SqliteStore::open_raw_for_tests(
    const std::filesystem::path& path) {
    return open(path);
}

base::Status SqliteStore::initialize_schema() {
    const base::Status status = exec_locked(kSchemaSql);
    if (!status.ok()) {
        return status;
    }
    return exec_locked("PRAGMA user_version = " + std::to_string(kCurrentSchemaVersion) + ";");
}

base::Status SqliteStore::execute_for_tests(const std::string& sql) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return exec_locked(sql);
}

base::Status SqliteStore::save_snapshot(const Timeline& timeline) {
    auto serialized = serialize_timeline(timeline);
    if (!serialized.ok()) {
        return serialized.status();
    }
    const std::vector<std::uint8_t> payload = std::move(serialized).value();
    const std::string id_text = timeline.id.to_string();
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement statement(api_, db_,
                        "INSERT INTO timeline_snapshots(timeline_id, version, payload, updated_at) "
                        "VALUES(?, ?, ?, ?) ON CONFLICT(timeline_id) DO UPDATE SET "
                        "version=excluded.version, payload=excluded.payload, "
                        "updated_at=excluded.updated_at;");
    if (!statement.valid()) {
        return statement.error("prepare save_snapshot");
    }
    base::Status status = bind_text(api_, statement.get(), 1, id_text);
    if (!status.ok()) {
        return status;
    }
    if (api_->bind_int64(statement.get(), 2, static_cast<long long>(timeline.version)) != 0 ||
        api_->bind_int64(statement.get(), 4, static_cast<long long>(now_ms())) != 0) {
        return statement.error("bind save_snapshot");
    }
    status = bind_blob(api_, statement.get(), 3, payload);
    if (!status.ok()) {
        return status;
    }
    if (api_->step(statement.get()) != kSqliteDone) {
        return statement.error("save_snapshot");
    }
    return base::Status::success();
}

base::Status SqliteStore::save_recovery_point(const Timeline& timeline) {
    auto serialized = serialize_timeline(timeline);
    if (!serialized.ok()) {
        return serialized.status();
    }
    const std::vector<std::uint8_t> payload = std::move(serialized).value();
    const std::string id_text = timeline.id.to_string();
    const std::lock_guard<std::mutex> lock(mutex_);
    {
        Statement statement(api_, db_,
                            "INSERT INTO recovery_points(timeline_id, version, payload, "
                            "created_at) VALUES(?, ?, ?, ?);");
        if (!statement.valid()) {
            return statement.error("prepare save_recovery_point");
        }
        base::Status status = bind_text(api_, statement.get(), 1, id_text);
        if (!status.ok()) {
            return status;
        }
        if (api_->bind_int64(statement.get(), 2, static_cast<long long>(timeline.version)) !=
                0 ||
            api_->bind_int64(statement.get(), 4, static_cast<long long>(now_ms())) != 0) {
            return statement.error("bind save_recovery_point");
        }
        status = bind_blob(api_, statement.get(), 3, payload);
        if (!status.ok()) {
            return status;
        }
        if (api_->step(statement.get()) != kSqliteDone) {
            return statement.error("save_recovery_point");
        }
    }
    return prune_locked(timeline.id, 50);
}

base::Status SqliteStore::prune_locked(const TimelineId& timeline_id, std::size_t keep) {
    const std::string id_text = timeline_id.to_string();
    Statement statement(
        api_, db_,
        "DELETE FROM recovery_points WHERE timeline_id = ? AND id NOT IN "
        "(SELECT id FROM recovery_points WHERE timeline_id = ? ORDER BY id DESC LIMIT ?);");
    if (!statement.valid()) {
        return statement.error("prepare prune_recovery_points");
    }
    base::Status status = bind_text(api_, statement.get(), 1, id_text);
    if (!status.ok()) {
        return status;
    }
    status = bind_text(api_, statement.get(), 2, id_text);
    if (!status.ok()) {
        return status;
    }
    if (api_->bind_int64(statement.get(), 3, static_cast<long long>(keep)) != 0) {
        return statement.error("bind prune_recovery_points");
    }
    if (api_->step(statement.get()) != kSqliteDone) {
        return statement.error("prune_recovery_points");
    }
    return base::Status::success();
}

base::Status SqliteStore::prune_recovery_points(const TimelineId& timeline_id,
                                                std::size_t keep) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return prune_locked(timeline_id, keep);
}

base::Result<std::shared_ptr<Timeline>> SqliteStore::load_snapshot(
    const TimelineId& timeline_id) const {
    const std::string id_text = timeline_id.to_string();
    std::vector<std::uint8_t> payload;
    TimelineVersion version = 0;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        Statement statement(api_, db_,
                            "SELECT version, payload FROM timeline_snapshots WHERE "
                            "timeline_id = ?;");
        if (!statement.valid()) {
            return statement.error("prepare load_snapshot");
        }
        const base::Status status = bind_text(api_, statement.get(), 1, id_text);
        if (!status.ok()) {
            return status;
        }
        const int step_result = api_->step(statement.get());
        if (step_result == kSqliteDone) {
            return base::Status::errorf(base::ErrorCode::kNotFound,
                                        "timeline snapshot not found: {}", id_text);
        }
        if (step_result != kSqliteRow) {
            return statement.error("load_snapshot");
        }
        version = static_cast<TimelineVersion>(api_->column_int64(statement.get(), 0));
        payload = column_blob_bytes(api_, statement.get(), 1);
    }
    auto decoded = deserialize_timeline(payload);
    if (!decoded.ok()) {
        return decoded.status();
    }
    auto timeline = std::make_shared<Timeline>(std::move(decoded).value());
    timeline->version = version;
    return std::shared_ptr<Timeline>(timeline);
}

base::Result<std::vector<RecoveryPoint>> SqliteStore::load_recovery_points(
    const TimelineId& timeline_id) const {
    const std::string id_text = timeline_id.to_string();
    std::vector<RecoveryPoint> points;
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement statement(api_, db_,
                        "SELECT id, version, payload, created_at FROM recovery_points "
                        "WHERE timeline_id = ? ORDER BY id ASC;");
    if (!statement.valid()) {
        return statement.error("prepare load_recovery_points");
    }
    const base::Status status = bind_text(api_, statement.get(), 1, id_text);
    if (!status.ok()) {
        return status;
    }
    while (true) {
        const int step_result = api_->step(statement.get());
        if (step_result == kSqliteDone) {
            break;
        }
        if (step_result != kSqliteRow) {
            return statement.error("load_recovery_points");
        }
        RecoveryPoint point;
        point.id = api_->column_int64(statement.get(), 0);
        point.version = static_cast<TimelineVersion>(api_->column_int64(statement.get(), 1));
        point.payload = column_blob_bytes(api_, statement.get(), 2);
        point.created_at = api_->column_int64(statement.get(), 3);
        points.push_back(std::move(point));
    }
    return points;
}

base::Status SqliteStore::save_media_keyframes(const std::string& media_id,
                                               const KeyframeIndex& index) {
    const std::lock_guard<std::mutex> lock(mutex_);
    base::Status status = exec_locked("BEGIN IMMEDIATE;");
    if (!status.ok()) {
        return status;
    }
    {
        Statement statement(api_, db_, "DELETE FROM media_keyframes WHERE media_id = ?;");
        if (!statement.valid()) {
            (void)exec_locked("ROLLBACK;");
            return statement.error("prepare delete keyframes");
        }
        status = bind_text(api_, statement.get(), 1, media_id);
        if (!status.ok() || api_->step(statement.get()) != kSqliteDone) {
            (void)exec_locked("ROLLBACK;");
            return status.ok() ? statement.error("delete keyframes") : status;
        }
    }
    {
        Statement statement(api_, db_,
                            "INSERT INTO media_keyframes(media_id, frame, byte_offset) "
                            "VALUES(?, ?, ?);");
        if (!statement.valid()) {
            (void)exec_locked("ROLLBACK;");
            return statement.error("prepare insert keyframes");
        }
        for (const KeyframeEntry& entry : index.entries()) {
            status = bind_text(api_, statement.get(), 1, media_id);
            if (!status.ok()) {
                (void)exec_locked("ROLLBACK;");
                return status;
            }
            if (api_->bind_int64(statement.get(), 2, static_cast<long long>(entry.frame)) !=
                    0 ||
                api_->bind_int64(statement.get(), 3,
                                 static_cast<long long>(entry.byte_offset)) != 0) {
                (void)exec_locked("ROLLBACK;");
                return statement.error("bind insert keyframes");
            }
            if (api_->step(statement.get()) != kSqliteDone) {
                (void)exec_locked("ROLLBACK;");
                return statement.error("insert keyframes");
            }
            api_->reset(statement.get());
            api_->clear_bindings(statement.get());
        }
    }
    return exec_locked("COMMIT;");
}

base::Result<KeyframeIndex> SqliteStore::load_media_keyframes(const std::string& media_id) const {
    KeyframeIndex index;
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement statement(api_, db_,
                        "SELECT frame, byte_offset FROM media_keyframes WHERE media_id = ? "
                        "ORDER BY frame ASC;");
    if (!statement.valid()) {
        return statement.error("prepare load keyframes");
    }
    const base::Status status = bind_text(api_, statement.get(), 1, media_id);
    if (!status.ok()) {
        return status;
    }
    while (true) {
        const int step_result = api_->step(statement.get());
        if (step_result == kSqliteDone) {
            break;
        }
        if (step_result != kSqliteRow) {
            return statement.error("load keyframes");
        }
        index.add(static_cast<FrameNumber>(api_->column_int64(statement.get(), 0)),
                  static_cast<std::int64_t>(api_->column_int64(statement.get(), 1)));
    }
    return index;
}

base::Status SqliteStore::backup_to(const std::filesystem::path& destination) const {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const base::Status status = exec_locked("PRAGMA wal_checkpoint(FULL);");
        if (!status.ok()) {
            return status;
        }
        std::error_code error;
        const auto parent = destination.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, error);
            if (error) {
                return base::Status::errorf(base::ErrorCode::kIoError,
                                            "failed to create backup directory: {}",
                                            error.message());
            }
        }
        std::filesystem::copy_file(path_, destination,
                                   std::filesystem::copy_options::overwrite_existing, error);
        if (error) {
            return base::Status::errorf(base::ErrorCode::kIoError,
                                        "failed to copy database backup: {}", error.message());
        }
    }
    return base::Status::success();
}

base::Result<std::string> SqliteStore::journal_mode() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return journal_mode_;
}

}  // namespace rookie::nle
