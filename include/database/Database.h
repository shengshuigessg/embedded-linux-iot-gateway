#pragma once

#include <cstdint>
#include <mutex>
#include <string>

struct sqlite3;
struct sqlite3_stmt;
struct Record;

class Database {
public:
    Database() = default;
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    Database(Database&&) = delete;
    Database& operator=(Database&&) = delete;

    bool open(const std::string& path);
    bool store(const Record& record, std::int64_t receivedAtMs);
    void close() noexcept;
    bool isOpen() const noexcept;
    std::string lastError() const;

private:
    void closeUnlocked() noexcept;

    mutable std::mutex mutex_;
    sqlite3* handle_ {nullptr};
    sqlite3_stmt* insert_ {nullptr};
    std::string lastError_;
};

