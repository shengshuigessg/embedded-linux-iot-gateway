#include "utils/Logger.h"

#include <chrono>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>

std::mutex Logger::mutex_;
std::ofstream Logger::file_;
Logger::Level Logger::minimumLevel_ = Logger::Level::Info;

bool Logger::initialize(const std::string& logPath, Level minimumLevel)
{
    std::lock_guard<std::mutex> lock(mutex_);

    if (file_.is_open()) {
        file_.flush();
        file_.close();
    }

    const std::filesystem::path path(logPath);
    std::error_code error;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            return false;
        }
    }

    file_.open(path, std::ios::out | std::ios::app);
    if (!file_.is_open()) {
        return false;
    }

    minimumLevel_ = minimumLevel;
    return true;
}

void Logger::shutdown()
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_.is_open()) {
        file_.flush();
        file_.close();
    }
}

void Logger::setLevel(Level minimumLevel)
{
    std::lock_guard<std::mutex> lock(mutex_);
    minimumLevel_ = minimumLevel;
}

void Logger::debug(const std::string& message)
{
    log(Level::Debug, message);
}

void Logger::info(const std::string& message)
{
    log(Level::Info, message);
}

void Logger::warn(const std::string& message)
{
    log(Level::Warn, message);
}

void Logger::error(const std::string& message)
{
    log(Level::Error, message);
}

void Logger::log(Level level, const std::string& message)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(level) < static_cast<int>(minimumLevel_)) {
        return;
    }

    const std::string line = timestamp() + " [" + levelName(level) + "] " + message;
    std::cout << line << std::endl;

    if (file_.is_open()) {
        file_ << line << '\n';
        file_.flush();
    }
}

const char* Logger::levelName(Level level) noexcept
{
    switch (level) {
    case Level::Debug:
        return "DEBUG";
    case Level::Info:
        return "INFO";
    case Level::Warn:
        return "WARN";
    case Level::Error:
        return "ERROR";
    }

    return "UNKNOWN";
}

std::string Logger::timestamp()
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t nowTime = std::chrono::system_clock::to_time_t(now);
    std::tm localTime {};

#ifdef _WIN32
    localtime_s(&localTime, &nowTime);
#else
    localtime_r(&nowTime, &localTime);
#endif

    std::ostringstream stream;
    stream << std::put_time(&localTime, "%Y-%m-%d %H:%M:%S");
    return stream.str();
}

