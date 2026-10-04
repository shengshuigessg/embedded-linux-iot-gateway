#include "config/Config.h"
#include "database/Database.h"
#include "utils/Logger.h"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

namespace {

volatile std::sig_atomic_t gShutdownRequested = 0;

struct CommandLineOptions {
    std::string configPath {"config/gateway.json"};
    bool configPathWasExplicit {false};
    bool disableSerial {false};
    bool showHelp {false};
};

void handleSignal(int signal) noexcept
{
    gShutdownRequested = signal;
}

void printUsage(const char* programName)
{
    std::cout
        << "Usage:\n\n"
        << programName << " [options]\n\n"
        << "Options:\n\n"
        << "  --config <path>    Configuration file path\n"
        << "  --disable-serial   Disable serial support\n"
        << "  --help             Show this help message\n";
}

bool parseCommandLine(int argc, char* argv[], CommandLineOptions& options, std::string& error)
{
    for (int index = 1; index < argc; ++index) {
        const std::string argument(argv[index]);
        if (argument == "--help") {
            options.showHelp = true;
        } else if (argument == "--disable-serial") {
            options.disableSerial = true;
        } else if (argument == "--config") {
            if (index + 1 >= argc) {
                error = "--config requires a path";
                return false;
            }
            options.configPath = argv[++index];
            options.configPathWasExplicit = true;
        } else {
            error = "unknown option: " + argument;
            return false;
        }
    }

    return true;
}

std::filesystem::path locateConfig(const CommandLineOptions& options)
{
    std::filesystem::path path(options.configPath);
    if (options.configPathWasExplicit || std::filesystem::exists(path)) {
        return path;
    }

    const std::filesystem::path parentCandidate = std::filesystem::path("..") / path;
    return std::filesystem::exists(parentCandidate) ? parentCandidate : path;
}

std::filesystem::path projectRootFor(const std::filesystem::path& configPath)
{
    std::filesystem::path absolutePath = std::filesystem::absolute(configPath).lexically_normal();
    const std::filesystem::path configDirectory = absolutePath.parent_path();
    if (configDirectory.filename() == "config") {
        return configDirectory.parent_path();
    }
    return configDirectory;
}

std::string resolveRuntimePath(
    const std::filesystem::path& projectRoot,
    const std::string& configuredPath)
{
    const std::filesystem::path path(configuredPath);
    return (path.is_absolute() ? path : projectRoot / path).lexically_normal().string();
}

Logger::Level parseLogLevel(std::string level)
{
    std::transform(level.begin(), level.end(), level.begin(), [](unsigned char character) {
        return static_cast<char>(std::toupper(character));
    });

    if (level == "DEBUG") {
        return Logger::Level::Debug;
    }
    if (level == "WARN") {
        return Logger::Level::Warn;
    }
    if (level == "ERROR") {
        return Logger::Level::Error;
    }
    return Logger::Level::Info;
}

} // namespace

int main(int argc, char* argv[])
{
    CommandLineOptions options;
    std::string commandLineError;
    if (!parseCommandLine(argc, argv, options, commandLineError)) {
        std::cerr << "Error: " << commandLineError << "\n\n";
        printUsage(argv[0]);
        return 2;
    }

    if (options.showHelp) {
        printUsage(argv[0]);
        return 0;
    }

    const std::filesystem::path configPath = locateConfig(options);
    Config config;
    if (!config.load(configPath.string())) {
        std::cerr << "Configuration error: " << config.lastError() << '\n';
        return 1;
    }

    const std::filesystem::path projectRoot = projectRootFor(configPath);
    const std::string logPath = resolveRuntimePath(projectRoot, config.logPath());
    if (!Logger::initialize(logPath, parseLogLevel(config.logLevel()))) {
        std::cerr << "Logger error: cannot open log file: " << logPath << '\n';
        return 1;
    }

    Logger::info("gateway starting");
    Logger::info("configuration loaded: " + std::filesystem::absolute(configPath).string());

    Database database;
    const std::string databasePath = resolveRuntimePath(projectRoot, config.databasePath());
    if (!database.open(databasePath)) {
        Logger::error("database open failed: " + database.lastError());
        Logger::shutdown();
        return 1;
    }
    Logger::info("database opened: " + databasePath);

    if (options.disableSerial || !config.serialEnabled()) {
        Logger::info("serial support disabled");
    }

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
#ifdef _WIN32
    std::signal(SIGBREAK, handleSignal);
#endif
    Logger::info("gateway running; press Ctrl+C to stop");

    constexpr auto kShutdownPollInterval = std::chrono::milliseconds(200);
    while (gShutdownRequested == 0) {
        std::this_thread::sleep_for(kShutdownPollInterval);
    }

    Logger::info("shutdown signal received");
    database.close();
    Logger::info("database closed");
    Logger::info("gateway stopped");
    Logger::shutdown();
    return 0;
}
