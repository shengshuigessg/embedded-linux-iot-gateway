#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "protocol/Record.h"

struct sqlite3;
struct sqlite3_stmt;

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
    bool loadLatest(std::optional<ReceivedSample>& sample);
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

