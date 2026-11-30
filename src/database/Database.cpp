#include "database/Database.h"
#include "protocol/Record.h"

#include <filesystem>
#include <memory>

#include <sqlite3.h>

namespace {

constexpr const char* kCreateSensorDataTable = R"sql(
CREATE TABLE IF NOT EXISTS sensor_data (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    device_id TEXT NOT NULL,
    temperature REAL,
    humidity REAL,
    timestamp INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS sensor_samples (
    id INTEGER PRIMARY KEY,
    source_id TEXT NOT NULL,
    seq INTEGER NOT NULL CHECK(seq >= 0),
    temperature_c REAL NOT NULL,
    received_at_ms INTEGER NOT NULL
);
)sql";

constexpr const char* kInsertSample = R"sql(
INSERT INTO sensor_samples (source_id, seq, temperature_c, received_at_ms)
VALUES (?1, ?2, ?3, ?4)
)sql";

} // namespace

Database::~Database()
{
    close();
}

bool Database::open(const std::string& path)
{
    std::lock_guard<std::mutex> lock(mutex_);
    closeUnlocked();

    const std::filesystem::path databasePath(path);
    std::error_code filesystemError;
    if (databasePath.has_parent_path()) {
        std::filesystem::create_directories(databasePath.parent_path(), filesystemError);
        if (filesystemError) {
            lastError_ = "cannot create database directory: " + filesystemError.message();
            return false;
        }
    }

    constexpr int kOpenFlags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
    const int openResult = sqlite3_open_v2(path.c_str(), &handle_, kOpenFlags, nullptr);
    if (openResult != SQLITE_OK) {
        lastError_ = handle_ != nullptr ? sqlite3_errmsg(handle_) : "sqlite3_open_v2 failed";
        closeUnlocked();
        return false;
    }

    constexpr int kBusyTimeoutMilliseconds = 250;
    if (sqlite3_busy_timeout(handle_, kBusyTimeoutMilliseconds) != SQLITE_OK) {
        lastError_ = sqlite3_errmsg(handle_);
        closeUnlocked();
        return false;
    }

    char* sqliteError = nullptr;
    const int schemaResult = sqlite3_exec(
        handle_, "PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL;", nullptr, nullptr, &sqliteError);
    if (schemaResult != SQLITE_OK) {
        lastError_ = sqliteError != nullptr ? sqliteError : sqlite3_errmsg(handle_);
        sqlite3_free(sqliteError);
        closeUnlocked();
        return false;
    }

    if (sqlite3_exec(handle_, kCreateSensorDataTable, nullptr, nullptr, nullptr) != SQLITE_OK
        || sqlite3_prepare_v2(handle_, kInsertSample, -1, &insert_, nullptr) != SQLITE_OK) {
        lastError_ = sqlite3_errmsg(handle_);
        closeUnlocked();
        return false;
    }

    lastError_.clear();
    return true;
}

bool Database::store(const Record& record, std::int64_t receivedAtMs)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (insert_ == nullptr) {
        lastError_ = "database is not open";
        return false;
    }

    int result = sqlite3_bind_text(insert_, 1, record.sourceId.c_str(), -1, SQLITE_TRANSIENT);
    if (result == SQLITE_OK) result = sqlite3_bind_int64(insert_, 2, record.seq);
    if (result == SQLITE_OK) result = sqlite3_bind_double(insert_, 3, record.temperatureC);
    if (result == SQLITE_OK) result = sqlite3_bind_int64(insert_, 4, receivedAtMs);
    if (result == SQLITE_OK) result = sqlite3_step(insert_);

    const bool done = result == SQLITE_DONE;
    if (!done) {
        lastError_ = sqlite3_errmsg(handle_);
    }
    const int resetResult = sqlite3_reset(insert_);
    sqlite3_clear_bindings(insert_);
    if (done && resetResult != SQLITE_OK) {
        lastError_ = sqlite3_errmsg(handle_);
        return false;
    }
    if (done) {
        lastError_.clear();
    }
    return done;
}

bool Database::loadLatest(std::optional<ReceivedSample>& sample)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (handle_ == nullptr) {
        lastError_ = "database is not open";
        return false;
    }

    sqlite3_stmt* raw = nullptr;
    const int prepared = sqlite3_prepare_v2(handle_,
        "SELECT source_id, seq, temperature_c, received_at_ms FROM sensor_samples ORDER BY id DESC LIMIT 1",
        -1, &raw, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(raw, sqlite3_finalize);
    if (prepared != SQLITE_OK) {
        lastError_ = sqlite3_errmsg(handle_);
        return false;
    }
    const int result = sqlite3_step(query.get());
    if (result == SQLITE_ROW) {
        const auto* source = sqlite3_column_text(query.get(), 0);
        if (source == nullptr) {
            lastError_ = "cannot read source_id from latest sample";
            return false;
        }
        sample = ReceivedSample{{1, reinterpret_cast<const char*>(source),
                                 sqlite3_column_int64(query.get(), 1), sqlite3_column_double(query.get(), 2)},
                                sqlite3_column_int64(query.get(), 3)};
    } else if (result == SQLITE_DONE) {
        sample.reset();
    } else {
        lastError_ = sqlite3_errmsg(handle_);
        return false;
    }
    lastError_.clear();
    return true;
}

void Database::close() noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    closeUnlocked();
}

bool Database::isOpen() const noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    return handle_ != nullptr;
}

std::string Database::lastError() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return lastError_;
}

void Database::closeUnlocked() noexcept
{
    if (insert_ != nullptr) {
        sqlite3_finalize(insert_);
        insert_ = nullptr;
    }
    if (handle_ != nullptr) {
        sqlite3_close(handle_);
        handle_ = nullptr;
    }
}

