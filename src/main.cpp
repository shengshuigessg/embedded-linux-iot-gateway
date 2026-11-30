#include "app/SerialInputLoop.h"
#include "config/Config.h"
#include "database/StorageWriter.h"
#include "http/StatusApi.h"
#include "protocol/Record.h"
#include "sensor/IioSampler.h"
#include "utils/Time.h"
#include "utils/Logger.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <signal.h>
#include <string>
#include <string_view>
#include <sys/signalfd.h>
#include <utility>

#include "utils/UniqueFd.h"

namespace {

struct CommandLineOptions {
    std::string configPath {"config/gateway.json"};
    bool configPathWasExplicit {false};
    bool disableSerial {false};
    bool exitOnDisconnect {false};
    bool showHelp {false};
    std::string serialDeviceOverride;   // --serial <path>：演示时指向 PTY 从端
    int baudRateOverride {0};           // --baud <n>：0 表示用配置文件的值
};

UniqueFd openShutdownSignal()
{
    sigset_t mask;
    ::sigemptyset(&mask);
    ::sigaddset(&mask, SIGINT);
    ::sigaddset(&mask, SIGTERM);

    // Configure the signal mask before starting any future worker threads.
    if (::sigprocmask(SIG_BLOCK, &mask, nullptr) == -1) {
        std::cerr << "sigprocmask: " << std::strerror(errno) << '\n';
        return {};
    }
    UniqueFd signalFd(::signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC));
    if (!signalFd.valid()) {
        std::cerr << "signalfd: " << std::strerror(errno) << '\n';
    }
    return signalFd;
}

void printUsage(const char* programName)
{
    std::cout
        << "Usage:\n\n"
        << programName << " [options]\n\n"
        << "Options:\n\n"
        << "  --config <path>    Configuration file path\n"
        << "  --serial <path>    Serial device override (e.g. /dev/pts/5)\n"
        << "  --baud <rate>      Baud rate override (default: from config)\n"
        << "  --disable-serial   Disable serial support\n"
        << "  --exit-on-disconnect  Exit when the serial device disconnects\n"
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
        } else if (argument == "--exit-on-disconnect") {
            options.exitOnDisconnect = true;
        } else if (argument == "--serial") {
            if (index + 1 >= argc) {
                error = "--serial requires a device path";
                return false;
            }
            options.serialDeviceOverride = argv[++index];
        } else if (argument == "--baud") {
            if (index + 1 >= argc) {
                error = "--baud requires a number";
                return false;
            }
            const std::string_view value(argv[++index]);
            const auto end = value.data() + value.size();
            int parsed = 0;
            const auto result = std::from_chars(value.data(), end, parsed);
            if (result.ec != std::errc{} || result.ptr != end || parsed <= 0 || parsed > 1000000) {
                error = "invalid baud rate: " + std::string(value);
                return false;
            }
            options.baudRateOverride = parsed;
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

std::string bytesOnDisk(const std::string& path)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    return error ? "unavailable" : std::to_string(size);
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

    const UniqueFd signalFd = openShutdownSignal();
    if (!signalFd.valid()) {
        return 1;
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

    StorageWriter storage(static_cast<std::size_t>(config.storageQueueCapacity()));
    const std::string databasePath = resolveRuntimePath(projectRoot, config.databasePath());
    if (!storage.start(databasePath)) {
        Logger::error(storage.summary().error);
        Logger::shutdown();
        return 1;
    }
    Logger::info("database opened: " + databasePath);

    // 串口是否启用：显式 --serial 视为请求启用；--disable-serial 优先级最高。
    const bool serialEnabled =
        !options.disableSerial && (config.serialEnabled() || !options.serialDeviceOverride.empty());
    const std::string serialDevice =
        options.serialDeviceOverride.empty() ? config.serialDevice() : options.serialDeviceOverride;
    const int serialBaudRate =
        options.baudRateOverride > 0 ? options.baudRateOverride : config.serialBaudrate();

    const RecordSink sampleSink = [&](Record record) {
        return storage.submit({std::move(record), unixMillis()});
    };
    std::atomic<SerialState> serialState{serialEnabled ? SerialState::Waiting : SerialState::Disabled};
    IioSampler iio;
    IioConfig iioConfig = config.iio();
    iioConfig.root = resolveRuntimePath(projectRoot, iioConfig.root);
    std::string startupError;
    if (!iio.start(std::move(iioConfig), sampleSink, startupError)) {
        Logger::error("IIO startup failed: " + startupError);
        storage.stop();
        Logger::shutdown();
        return 1;
    }
    HttpServer http;
    if (config.httpEnabled()) {
        if (!http.start(config.httpPort(), [&](std::string_view path) {
                return statusResponse(path, storage.summary(), serialState.load(), iio.status(), config.httpStaleAfterMs());
            }, startupError)) {
            Logger::error("HTTP startup failed: " + startupError);
            iio.stop();
            storage.stop();
            Logger::shutdown();
            return 1;
        }
        Logger::info("HTTP listening on 127.0.0.1:" + std::to_string(http.port()));
    }

    if (serialEnabled) {
        Logger::info("serial input starting: " + serialDevice + " @ "
                     + std::to_string(serialBaudRate));
    } else {
        Logger::info("serial support disabled");
        Logger::info("gateway running; press Ctrl+C to stop");
    }
    const int exitCode = runSerialInputLoop(serialEnabled ? serialDevice : std::string{},
        serialBaudRate, signalFd.get(), storage.failureFd(), !options.exitOnDisconnect, serialState,
        sampleSink);

    http.stop();
    iio.stop();
    storage.stop();
    const auto summary = storage.summary();
    if (!summary.error.empty()) Logger::error(summary.error);
    Logger::info("storage summary: accepted=" + std::to_string(summary.accepted)
                 + " rejected=" + std::to_string(summary.rejected)
                 + " committed=" + std::to_string(summary.committed)
                 + " failed=" + std::to_string(summary.failed)
                 + " abandoned=" + std::to_string(summary.abandoned)
                 + " peak=" + std::to_string(summary.peak));
    if (summary.latest) {
        Logger::info("latest committed sample: source=" + summary.latest->record.sourceId
                     + " seq=" + std::to_string(summary.latest->record.seq));
    }
    Logger::info("database closed");
    Logger::info("runtime file sizes: database_bytes=" + bytesOnDisk(databasePath)
                 + " log_bytes=" + bytesOnDisk(logPath));
    Logger::info("gateway stopped");
    Logger::shutdown();
    return !summary.error.empty() || summary.abandoned != 0 ? 1 : exitCode;
}
