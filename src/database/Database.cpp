#include "database/Database.h"

#include <filesystem>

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

    constexpr int kBusyTimeoutMilliseconds = 5000;
    sqlite3_busy_timeout(handle_, kBusyTimeoutMilliseconds);

    char* sqliteError = nullptr;
    const int schemaResult = sqlite3_exec(
        handle_, kCreateSensorDataTable, nullptr, nullptr, &sqliteError);
    if (schemaResult != SQLITE_OK) {
        lastError_ = sqliteError != nullptr ? sqliteError : "failed to create database schema";
        sqlite3_free(sqliteError);
        closeUnlocked();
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
    if (handle_ != nullptr) {
        sqlite3_close(handle_);
        handle_ = nullptr;
    }
}

