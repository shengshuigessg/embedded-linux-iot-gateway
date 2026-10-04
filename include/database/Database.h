#pragma once

#include <mutex>
#include <string>

struct sqlite3;

class Database {
public:
    Database() = default;
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    Database(Database&&) = delete;
    Database& operator=(Database&&) = delete;

    bool open(const std::string& path);
    void close() noexcept;
    bool isOpen() const noexcept;
    std::string lastError() const;

private:
    void closeUnlocked() noexcept;

    mutable std::mutex mutex_;
    sqlite3* handle_ {nullptr};
    std::string lastError_;
};

