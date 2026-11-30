#include "config/Config.h"

#include <fstream>
#include <limits>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace {

int requireInteger(const nlohmann::json& value, const char* field)
{
    if (value.is_number_unsigned()) {
        const auto number = value.get<nlohmann::json::number_unsigned_t>();
        if (number <= static_cast<nlohmann::json::number_unsigned_t>(std::numeric_limits<int>::max())) {
            return static_cast<int>(number);
        }
    } else if (value.is_number_integer()) {
        const auto number = value.get<nlohmann::json::number_integer_t>();
        if (number >= std::numeric_limits<int>::min() && number <= std::numeric_limits<int>::max()) {
            return static_cast<int>(number);
        }
    }
    throw std::runtime_error(std::string(field) + " must be an integer within the supported range");
}

void requirePort(int port, const char* field)
{
    constexpr int kMinimumPort = 1;
    constexpr int kMaximumPort = 65535;
    if (port < kMinimumPort || port > kMaximumPort) {
        throw std::runtime_error(std::string(field) + " must be between 1 and 65535");
    }
}

void requirePositive(int value, const char* field)
{
    if (value <= 0) {
        throw std::runtime_error(std::string(field) + " must be greater than zero");
    }
}

} // namespace

bool Config::load(const std::string& path)
{
    try {
        std::ifstream input(path);
        if (!input.is_open()) {
            lastError_ = "cannot open configuration file: " + path;
            return false;
        }

        nlohmann::json document;
        input >> document;

        const auto& gateway = document.at("gateway");
        const auto& sensor = document.at("sensor");
        const auto& database = document.at("database");
        const auto& http = document.at("http");
        const auto& tcp = document.at("tcp");

        const std::string gatewayName = gateway.at("name").get<std::string>();
        const std::string gatewayDeviceId = gateway.at("device_id").get<std::string>();
        const int sensorInterval = requireInteger(sensor.at("interval"), "sensor.interval");
        const std::string databasePath = database.at("path").get<std::string>();
        const std::string httpHost = http.at("host").get<std::string>();
        const int httpPort = requireInteger(http.at("port"), "http.port");
        const std::string tcpServer = tcp.at("server").get<std::string>();
        const int tcpPort = requireInteger(tcp.at("port"), "tcp.port");

        requirePositive(sensorInterval, "sensor.interval");
        requirePort(httpPort, "http.port");
        requirePort(tcpPort, "tcp.port");

        if (gatewayName.empty() || gatewayDeviceId.empty() || databasePath.empty()
            || httpHost.empty() || tcpServer.empty()) {
            throw std::runtime_error("required string configuration values must not be empty");
        }

        const Config defaults;
        std::string logPath = defaults.logPath_;
        std::string logLevel = defaults.logLevel_;
        if (document.contains("logging")) {
            const auto& logging = document.at("logging");
            logPath = logging.value("path", logPath);
            logLevel = logging.value("level", logLevel);
            if (logPath.empty()) {
                throw std::runtime_error("logging.path must not be empty");
            }
        }

        bool serialEnabled = defaults.serialEnabled_;
        std::string serialDevice = defaults.serialDevice_;
        int serialBaudrate = defaults.serialBaudrate_;
        if (document.contains("serial")) {
            const auto& serial = document.at("serial");
            serialEnabled = serial.value("enabled", serialEnabled);
            serialDevice = serial.value("device", serialDevice);
            if (serial.contains("baudrate")) {
                serialBaudrate = requireInteger(serial.at("baudrate"), "serial.baudrate");
            }
            requirePositive(serialBaudrate, "serial.baudrate");
            if (serialDevice.empty()) {
                throw std::runtime_error("serial.device must not be empty");
            }
        }

        int storageQueueCapacity = defaults.storageQueueCapacity_;
        if (document.contains("storage")) {
            const auto& storage = document.at("storage");
            if (!storage.is_object()) throw std::runtime_error("storage must be an object");
            if (storage.contains("queue_capacity")) {
                storageQueueCapacity = requireInteger(storage.at("queue_capacity"), "storage.queue_capacity");
                if (storageQueueCapacity < 1 || storageQueueCapacity > 65536) {
                    throw std::runtime_error("storage.queue_capacity must be between 1 and 65536");
                }
            }
        }

        gatewayName_ = gatewayName;
        gatewayDeviceId_ = gatewayDeviceId;
        sensorInterval_ = sensorInterval;
        databasePath_ = databasePath;
        logPath_ = logPath;
        logLevel_ = logLevel;
        httpHost_ = httpHost;
        httpPort_ = httpPort;
        tcpServer_ = tcpServer;
        tcpPort_ = tcpPort;
        serialEnabled_ = serialEnabled;
        serialDevice_ = serialDevice;
        serialBaudrate_ = serialBaudrate;
        storageQueueCapacity_ = storageQueueCapacity;
        lastError_.clear();
        return true;
    } catch (const nlohmann::json::exception& error) {
        lastError_ = std::string("invalid JSON configuration: ") + error.what();
    } catch (const std::exception& error) {
        lastError_ = error.what();
    }

    return false;
}

const std::string& Config::gatewayName() const noexcept
{
    return gatewayName_;
}

const std::string& Config::gatewayDeviceId() const noexcept
{
    return gatewayDeviceId_;
}

int Config::sensorInterval() const noexcept
{
    return sensorInterval_;
}

const std::string& Config::databasePath() const noexcept
{
    return databasePath_;
}

const std::string& Config::logPath() const noexcept
{
    return logPath_;
}

const std::string& Config::logLevel() const noexcept
{
    return logLevel_;
}

const std::string& Config::httpHost() const noexcept
{
    return httpHost_;
}

int Config::httpPort() const noexcept
{
    return httpPort_;
}

const std::string& Config::tcpServer() const noexcept
{
    return tcpServer_;
}

int Config::tcpPort() const noexcept
{
    return tcpPort_;
}

bool Config::serialEnabled() const noexcept
{
    return serialEnabled_;
}

const std::string& Config::serialDevice() const noexcept
{
    return serialDevice_;
}

int Config::serialBaudrate() const noexcept
{
    return serialBaudrate_;
}

const std::string& Config::lastError() const noexcept
{
    return lastError_;
}

