#pragma once

#include <fstream>
#include <mutex>
#include <string>

class Logger {
public:
    enum class Level {
        Debug = 0,
        Info,
        Warn,
        Error
    };

    Logger() = delete;

    static bool initialize(const std::string& logPath, Level minimumLevel = Level::Info);
    static void shutdown();
    static void setLevel(Level minimumLevel);

    static void debug(const std::string& message);
    static void info(const std::string& message);
    static void warn(const std::string& message);
    static void error(const std::string& message);

private:
    static void log(Level level, const std::string& message);
    static const char* levelName(Level level) noexcept;
    static std::string timestamp();

    static std::mutex mutex_;
    static std::ofstream file_;
    static Level minimumLevel_;
};

