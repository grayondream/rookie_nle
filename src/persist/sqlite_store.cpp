#include "persist/sqlite_store.h"

#include <chrono>
#include <cstring>
#include <limits>
#include <span>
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
CREATE TABLE IF NOT EXISTS project_info (
    id                 INTEGER PRIMARY KEY CHECK(id = 1),
    project_id         TEXT    NOT NULL,
    timeline_id        TEXT    NOT NULL,
    name               TEXT    NOT NULL,
    frame_rate_num     INTEGER NOT NULL,
    frame_rate_den     INTEGER NOT NULL,
    width              INTEGER NOT NULL,
    height             INTEGER NOT NULL,
    audio_sample_rate  INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS media_assets (
    media_id TEXT PRIMARY KEY,
    payload  BLOB NOT NULL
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

void append_u64(std::vector<std::uint8_t>& bytes, std::uint64_t value) {
    for (int index = 0; index < 8; ++index) {
        bytes.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
    }
}

void append_i64(std::vector<std::uint8_t>& bytes, std::int64_t value) {
    append_u64(bytes, static_cast<std::uint64_t>(value));
}

void append_string(std::vector<std::uint8_t>& bytes, const std::string& value) {
    append_u64(bytes, static_cast<std::uint64_t>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
}

bool read_u64(std::span<const std::uint8_t> bytes, std::size_t& offset, std::uint64_t& value) {
    if (bytes.size() - offset < 8) {
        return false;
    }
    value = 0;
    for (int index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(bytes[offset + static_cast<std::size_t>(index)])
                 << (index * 8);
    }
    offset += 8;
    return true;
}

bool read_i64(std::span<const std::uint8_t> bytes, std::size_t& offset, std::int64_t& value) {
    std::uint64_t raw = 0;
    if (!read_u64(bytes, offset, raw)) {
        return false;
    }
    value = static_cast<std::int64_t>(raw);
    return true;
}

bool read_string(std::span<const std::uint8_t> bytes, std::size_t& offset, std::string& value) {
    std::uint64_t size = 0;
    if (!read_u64(bytes, offset, size) || size > bytes.size() - offset) {
        return false;
    }
    value.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                 bytes.begin() + static_cast<std::ptrdiff_t>(offset + size));
    offset += static_cast<std::size_t>(size);
    return true;
}

std::vector<std::uint8_t> encode_media_asset(const StoredMediaAsset& asset) {
    std::vector<std::uint8_t> bytes;
    append_u64(bytes, asset.id.hi);
    append_u64(bytes, asset.id.lo);
    append_u64(bytes, asset.media.media_id.hi);
    append_u64(bytes, asset.media.media_id.lo);
    append_string(bytes, asset.media.path);
    append_u64(bytes, asset.media.file_size);
    append_i64(bytes, asset.media.mtime_ns);
    append_u64(bytes, asset.media.hash_prefix);
    append_i64(bytes, asset.media.stream_index);
    append_i64(bytes, asset.media.resolution.width);
    append_i64(bytes, asset.media.resolution.height);
    append_u64(bytes, static_cast<std::uint64_t>(asset.media.pixel_format));
    append_i64(bytes, asset.media.sample_rate);
    append_u64(bytes, asset.media.offline ? 1U : 0U);
    append_string(bytes, asset.display_name);
    append_u64(bytes, static_cast<std::uint64_t>(asset.type));
    append_i64(bytes, asset.frame_rate.num);
    append_i64(bytes, asset.frame_rate.den);
    append_i64(bytes, asset.duration);
    append_i64(bytes, asset.sample_rate);
    append_u64(bytes, asset.offline ? 1U : 0U);
    append_u64(bytes, static_cast<std::uint64_t>(asset.proxy_mode));
    append_string(bytes, asset.thumbnail_path);
    append_u64(bytes, asset.ai_generated ? 1U : 0U);
    append_u64(bytes, static_cast<std::uint64_t>(asset.tags.size()));
    for (const MediaTagSnapshot& tag : asset.tags) {
        append_string(bytes, tag.key);
        append_string(bytes, tag.label);
        append_i64(bytes, static_cast<std::int64_t>(tag.confidence * 10000.0F));
    }
    append_u64(bytes, static_cast<std::uint64_t>(asset.segments.size()));
    for (const SemanticSegmentSnapshot& segment : asset.segments) {
        append_string(bytes, segment.id);
        append_i64(bytes, segment.range.start);
        append_i64(bytes, segment.range.duration);
        append_string(bytes, segment.label);
        append_i64(bytes, static_cast<std::int64_t>(segment.confidence * 10000.0F));
        append_u64(bytes, static_cast<std::uint64_t>(segment.keywords.size()));
        for (const std::string& keyword : segment.keywords) {
            append_string(bytes, keyword);
        }
    }
    append_i64(bytes, asset.semantic_index.indexed_segments);
    append_u64(bytes, asset.semantic_index.local ? 1U : 0U);
    append_u64(bytes, asset.semantic_index.cloud ? 1U : 0U);
    append_string(bytes, asset.semantic_index.status);
    return bytes;
}

bool decode_media_asset(std::span<const std::uint8_t> bytes, StoredMediaAsset& asset) {
    std::size_t offset = 0;
    std::uint64_t u64 = 0;
    std::int64_t i64 = 0;
    if (!read_u64(bytes, offset, asset.id.hi) || !read_u64(bytes, offset, asset.id.lo) ||
        !read_u64(bytes, offset, asset.media.media_id.hi) ||
        !read_u64(bytes, offset, asset.media.media_id.lo) ||
        !read_string(bytes, offset, asset.media.path) ||
        !read_u64(bytes, offset, asset.media.file_size) ||
        !read_i64(bytes, offset, asset.media.mtime_ns) ||
        !read_u64(bytes, offset, asset.media.hash_prefix) ||
        !read_i64(bytes, offset, i64)) {
        return false;
    }
    asset.media.stream_index = static_cast<std::int32_t>(i64);
    if (!read_i64(bytes, offset, i64)) {
        return false;
    }
    asset.media.resolution.width = static_cast<std::int32_t>(i64);
    if (!read_i64(bytes, offset, i64)) {
        return false;
    }
    asset.media.resolution.height = static_cast<std::int32_t>(i64);
    if (!read_u64(bytes, offset, u64)) {
        return false;
    }
    asset.media.pixel_format = static_cast<PixelFormat>(u64);
    if (!read_i64(bytes, offset, i64)) {
        return false;
    }
    asset.media.sample_rate = static_cast<std::int32_t>(i64);
    if (!read_u64(bytes, offset, u64)) {
        return false;
    }
    asset.media.offline = u64 != 0;
    if (!read_string(bytes, offset, asset.display_name) ||
        !read_u64(bytes, offset, u64)) {
        return false;
    }
    asset.type = static_cast<MediaType>(u64);
    if (!read_i64(bytes, offset, asset.frame_rate.num) ||
        !read_i64(bytes, offset, asset.frame_rate.den) ||
        !read_i64(bytes, offset, asset.duration) ||
        !read_i64(bytes, offset, i64)) {
        return false;
    }
    asset.sample_rate = static_cast<int>(i64);
    if (!read_u64(bytes, offset, u64)) {
        return false;
    }
    asset.offline = u64 != 0;
    if (!read_u64(bytes, offset, u64)) {
        return false;
    }
    asset.proxy_mode = static_cast<ProxyMode>(u64);
    if (offset == bytes.size()) {
        return true;
    }
    if (!read_string(bytes, offset, asset.thumbnail_path) ||
        !read_u64(bytes, offset, u64)) {
        return false;
    }
    asset.ai_generated = u64 != 0;
    std::uint64_t count = 0;
    if (!read_u64(bytes, offset, count) || count > 100000) {
        return false;
    }
    for (std::uint64_t index = 0; index < count; ++index) {
        MediaTagSnapshot tag;
        if (!read_string(bytes, offset, tag.key) ||
            !read_string(bytes, offset, tag.label) || !read_i64(bytes, offset, i64)) {
            return false;
        }
        tag.confidence = static_cast<float>(i64) / 10000.0F;
        asset.tags.push_back(std::move(tag));
    }
    if (!read_u64(bytes, offset, count) || count > 100000) {
        return false;
    }
    for (std::uint64_t index = 0; index < count; ++index) {
        SemanticSegmentSnapshot segment;
        if (!read_string(bytes, offset, segment.id) ||
            !read_i64(bytes, offset, segment.range.start) ||
            !read_i64(bytes, offset, segment.range.duration) ||
            !read_string(bytes, offset, segment.label) ||
            !read_i64(bytes, offset, i64)) {
            return false;
        }
        segment.confidence = static_cast<float>(i64) / 10000.0F;
        std::uint64_t keyword_count = 0;
        if (!read_u64(bytes, offset, keyword_count) || keyword_count > 100000) {
            return false;
        }
        for (std::uint64_t keyword_index = 0; keyword_index < keyword_count;
             ++keyword_index) {
            std::string keyword;
            if (!read_string(bytes, offset, keyword)) {
                return false;
            }
            segment.keywords.push_back(std::move(keyword));
        }
        asset.segments.push_back(std::move(segment));
    }
    if (!read_i64(bytes, offset, i64)) {
        return false;
    }
    asset.semantic_index.indexed_segments = static_cast<int>(i64);
    if (!read_u64(bytes, offset, u64)) {
        return false;
    }
    asset.semantic_index.local = u64 != 0;
    if (!read_u64(bytes, offset, u64)) {
        return false;
    }
    asset.semantic_index.cloud = u64 != 0;
    if (!read_string(bytes, offset, asset.semantic_index.status)) {
        return false;
    }
    return offset == bytes.size();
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
    if (schema_version > kCurrentDatabaseSchemaVersion) {
        return base::Status::errorf(
            base::ErrorCode::kNotSupported,
            "database schema version {} is newer than supported version {}", schema_version,
            kCurrentDatabaseSchemaVersion);
    }
    if (schema_version < kCurrentDatabaseSchemaVersion) {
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
    return exec_locked("PRAGMA user_version = " +
                       std::to_string(kCurrentDatabaseSchemaVersion) + ";");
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

base::Status SqliteStore::save_project_info(const StoredProjectInfo& info) {
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement statement(
        api_, db_,
        "INSERT INTO project_info(id, project_id, timeline_id, name, frame_rate_num, "
        "frame_rate_den, width, height, audio_sample_rate) VALUES(1, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(id) DO UPDATE SET project_id=excluded.project_id, "
        "timeline_id=excluded.timeline_id, name=excluded.name, "
        "frame_rate_num=excluded.frame_rate_num, frame_rate_den=excluded.frame_rate_den, "
        "width=excluded.width, height=excluded.height, "
        "audio_sample_rate=excluded.audio_sample_rate;");
    if (!statement.valid()) {
        return statement.error("prepare save_project_info");
    }
    const std::string project_id_text = info.project_id.to_string();
    const std::string timeline_id_text = info.timeline_id.to_string();
    base::Status status = bind_text(api_, statement.get(), 1, project_id_text);
    if (!status.ok()) {
        return status;
    }
    status = bind_text(api_, statement.get(), 2, timeline_id_text);
    if (!status.ok()) {
        return status;
    }
    status = bind_text(api_, statement.get(), 3, info.name);
    if (!status.ok()) {
        return status;
    }
    if (api_->bind_int64(statement.get(), 4, info.frame_rate.num) != 0 ||
        api_->bind_int64(statement.get(), 5, info.frame_rate.den) != 0 ||
        api_->bind_int64(statement.get(), 6, info.resolution.width) != 0 ||
        api_->bind_int64(statement.get(), 7, info.resolution.height) != 0 ||
        api_->bind_int64(statement.get(), 8, info.audio_sample_rate) != 0) {
        return statement.error("bind save_project_info");
    }
    if (api_->step(statement.get()) != kSqliteDone) {
        return statement.error("save_project_info");
    }
    return base::Status::success();
}

base::Status SqliteStore::save_media_assets(const std::vector<StoredMediaAsset>& assets) {
    const std::lock_guard<std::mutex> lock(mutex_);
    base::Status status = exec_locked("BEGIN IMMEDIATE;");
    if (!status.ok()) {
        return status;
    }
    status = exec_locked("DELETE FROM media_assets;");
    if (!status.ok()) {
        (void)exec_locked("ROLLBACK;");
        return status;
    }
    for (const StoredMediaAsset& asset : assets) {
        Statement statement(api_, db_,
                            "INSERT INTO media_assets(media_id, payload) VALUES(?, ?);");
        if (!statement.valid()) {
            (void)exec_locked("ROLLBACK;");
            return statement.error("prepare save_media_assets");
        }
        const std::string media_id_text = asset.id.to_string();
        status = bind_text(api_, statement.get(), 1, media_id_text);
        if (!status.ok()) {
            (void)exec_locked("ROLLBACK;");
            return status;
        }
        const std::vector<std::uint8_t> payload = encode_media_asset(asset);
        status = bind_blob(api_, statement.get(), 2, payload);
        if (!status.ok()) {
            (void)exec_locked("ROLLBACK;");
            return status;
        }
        if (api_->step(statement.get()) != kSqliteDone) {
            (void)exec_locked("ROLLBACK;");
            return statement.error("save_media_assets");
        }
    }
    return exec_locked("COMMIT;");
}

base::Result<std::optional<StoredProjectInfo>> SqliteStore::load_project_info() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement statement(api_, db_,
                        "SELECT project_id, timeline_id, name, frame_rate_num, "
                        "frame_rate_den, width, height, audio_sample_rate "
                        "FROM project_info WHERE id = 1;");
    if (!statement.valid()) {
        return statement.error("prepare load_project_info");
    }
    const int step_result = api_->step(statement.get());
    if (step_result == kSqliteDone) {
        return std::optional<StoredProjectInfo>{};
    }
    if (step_result != kSqliteRow) {
        return statement.error("load_project_info");
    }
    const auto column_text = [this, &statement](int column) {
        std::string text;
        const unsigned char* raw = api_->column_text(statement.get(), column);
        if (raw != nullptr) {
            for (const unsigned char* cursor = raw; *cursor != 0; ++cursor) {
                text.push_back(static_cast<char>(*cursor));
            }
        }
        return text;
    };
    StoredProjectInfo info;
    const auto project_id = UUID128::from_string(column_text(0));
    const auto timeline_id = UUID128::from_string(column_text(1));
    if (!project_id.has_value() || !timeline_id.has_value()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "stored project identifiers are invalid");
    }
    info.project_id = *project_id;
    info.timeline_id = *timeline_id;
    info.name = column_text(2);
    info.frame_rate = Rational{api_->column_int64(statement.get(), 3),
                               api_->column_int64(statement.get(), 4)};
    info.resolution = {static_cast<std::int32_t>(api_->column_int64(statement.get(), 5)),
                       static_cast<std::int32_t>(api_->column_int64(statement.get(), 6))};
    info.audio_sample_rate = static_cast<int>(api_->column_int64(statement.get(), 7));
    return std::optional<StoredProjectInfo>{std::move(info)};
}

base::Status SqliteStore::save_project_bundle(const StoredProjectInfo& info,
                                              const std::vector<StoredMediaAsset>& assets,
                                              const Timeline& timeline) {
    auto serialized = serialize_timeline(timeline);
    if (!serialized.ok()) {
        return serialized.status();
    }
    const std::vector<std::uint8_t> payload = std::move(serialized).value();
    const std::string project_id_text = info.project_id.to_string();
    const std::string timeline_id_text = info.timeline_id.to_string();
    const std::string timeline_key_text = timeline.id.to_string();
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto fail = [this](base::Status status) {
        (void)exec_locked("ROLLBACK;");
        return status;
    };
    base::Status status = exec_locked("BEGIN IMMEDIATE;");
    if (!status.ok()) {
        return status;
    }
    {
        Statement statement(
            api_, db_,
            "INSERT INTO project_info(id, project_id, timeline_id, name, frame_rate_num, "
            "frame_rate_den, width, height, audio_sample_rate) VALUES(1, ?, ?, ?, ?, ?, ?, ?, ?) "
            "ON CONFLICT(id) DO UPDATE SET project_id=excluded.project_id, "
            "timeline_id=excluded.timeline_id, name=excluded.name, "
            "frame_rate_num=excluded.frame_rate_num, frame_rate_den=excluded.frame_rate_den, "
            "width=excluded.width, height=excluded.height, "
            "audio_sample_rate=excluded.audio_sample_rate;");
        if (!statement.valid()) {
            return fail(statement.error("prepare save_project_bundle info"));
        }
        status = bind_text(api_, statement.get(), 1, project_id_text);
        if (!status.ok()) {
            return fail(status);
        }
        status = bind_text(api_, statement.get(), 2, timeline_id_text);
        if (!status.ok()) {
            return fail(status);
        }
        status = bind_text(api_, statement.get(), 3, info.name);
        if (!status.ok()) {
            return fail(status);
        }
        if (api_->bind_int64(statement.get(), 4, info.frame_rate.num) != 0 ||
            api_->bind_int64(statement.get(), 5, info.frame_rate.den) != 0 ||
            api_->bind_int64(statement.get(), 6, info.resolution.width) != 0 ||
            api_->bind_int64(statement.get(), 7, info.resolution.height) != 0 ||
            api_->bind_int64(statement.get(), 8, info.audio_sample_rate) != 0) {
            return fail(statement.error("bind save_project_bundle info"));
        }
        if (api_->step(statement.get()) != kSqliteDone) {
            return fail(statement.error("save_project_bundle info"));
        }
    }
    status = exec_locked("DELETE FROM media_assets;");
    if (!status.ok()) {
        return fail(status);
    }
    for (const StoredMediaAsset& asset : assets) {
        Statement statement(api_, db_,
                            "INSERT INTO media_assets(media_id, payload) VALUES(?, ?);");
        if (!statement.valid()) {
            return fail(statement.error("prepare save_project_bundle media"));
        }
        const std::string media_id_text = asset.id.to_string();
        status = bind_text(api_, statement.get(), 1, media_id_text);
        if (!status.ok()) {
            return fail(status);
        }
        const std::vector<std::uint8_t> media_payload = encode_media_asset(asset);
        status = bind_blob(api_, statement.get(), 2, media_payload);
        if (!status.ok()) {
            return fail(status);
        }
        if (api_->step(statement.get()) != kSqliteDone) {
            return fail(statement.error("save_project_bundle media"));
        }
    }
    {
        Statement statement(
            api_, db_,
            "INSERT INTO timeline_snapshots(timeline_id, version, payload, updated_at) "
            "VALUES(?, ?, ?, ?) ON CONFLICT(timeline_id) DO UPDATE SET "
            "version=excluded.version, payload=excluded.payload, "
            "updated_at=excluded.updated_at;");
        if (!statement.valid()) {
            return fail(statement.error("prepare save_project_bundle snapshot"));
        }
        status = bind_text(api_, statement.get(), 1, timeline_key_text);
        if (!status.ok()) {
            return fail(status);
        }
        if (api_->bind_int64(statement.get(), 2,
                             static_cast<long long>(timeline.version)) != 0 ||
            api_->bind_int64(statement.get(), 4,
                             static_cast<long long>(now_ms())) != 0) {
            return fail(statement.error("bind save_project_bundle snapshot"));
        }
        status = bind_blob(api_, statement.get(), 3, payload);
        if (!status.ok()) {
            return fail(status);
        }
        if (api_->step(statement.get()) != kSqliteDone) {
            return fail(statement.error("save_project_bundle snapshot"));
        }
    }
    {
        Statement statement(
            api_, db_,
            "INSERT INTO recovery_points(timeline_id, version, payload, created_at) "
            "VALUES(?, ?, ?, ?);");
        if (!statement.valid()) {
            return fail(statement.error("prepare save_project_bundle recovery"));
        }
        status = bind_text(api_, statement.get(), 1, timeline_key_text);
        if (!status.ok()) {
            return fail(status);
        }
        if (api_->bind_int64(statement.get(), 2,
                             static_cast<long long>(timeline.version)) != 0 ||
            api_->bind_int64(statement.get(), 4,
                             static_cast<long long>(now_ms())) != 0) {
            return fail(statement.error("bind save_project_bundle recovery"));
        }
        status = bind_blob(api_, statement.get(), 3, payload);
        if (!status.ok()) {
            return fail(status);
        }
        if (api_->step(statement.get()) != kSqliteDone) {
            return fail(statement.error("save_project_bundle recovery"));
        }
    }
    status = prune_locked(timeline.id, 50);
    if (!status.ok()) {
        return fail(status);
    }
    return exec_locked("COMMIT;");
}

base::Result<std::vector<StoredMediaAsset>> SqliteStore::load_media_assets() const {
    std::vector<StoredMediaAsset> assets;
    const std::lock_guard<std::mutex> lock(mutex_);
    Statement statement(api_, db_, "SELECT payload FROM media_assets ORDER BY media_id ASC;");
    if (!statement.valid()) {
        return statement.error("prepare load_media_assets");
    }
    while (true) {
        const int step_result = api_->step(statement.get());
        if (step_result == kSqliteDone) {
            break;
        }
        if (step_result != kSqliteRow) {
            return statement.error("load_media_assets");
        }
        const std::vector<std::uint8_t> payload =
            column_blob_bytes(api_, statement.get(), 0);
        StoredMediaAsset asset;
        if (!decode_media_asset(payload, asset)) {
            return base::Status::error(base::ErrorCode::kInvalidArgument,
                                       "stored media asset payload is corrupted");
        }
        assets.push_back(std::move(asset));
    }
    return assets;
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
