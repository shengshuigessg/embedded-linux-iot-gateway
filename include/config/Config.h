#pragma once

#include <string>

class Config {
public:
    bool load(const std::string& path);

    const std::string& gatewayName() const noexcept;
    const std::string& gatewayDeviceId() const noexcept;
    int sensorInterval() const noexcept;
    const std::string& databasePath() const noexcept;
    const std::string& logPath() const noexcept;
    const std::string& logLevel() const noexcept;
    const std::string& httpHost() const noexcept;
    int httpPort() const noexcept;
    const std::string& tcpServer() const noexcept;
    int tcpPort() const noexcept;
    bool serialEnabled() const noexcept;
    const std::string& serialDevice() const noexcept;
    int serialBaudrate() const noexcept;
    int storageQueueCapacity() const noexcept { return storageQueueCapacity_; }
    const std::string& lastError() const noexcept;

private:
    std::string gatewayName_ {"linux-gateway"};
    std::string gatewayDeviceId_ {"gateway_001"};
    int sensorInterval_ {2};
    std::string databasePath_ {"data/gateway.db"};
    std::string logPath_ {"logs/gateway.log"};
    std::string logLevel_ {"INFO"};
    std::string httpHost_ {"0.0.0.0"};
    int httpPort_ {8080};
    std::string tcpServer_ {"127.0.0.1"};
    int tcpPort_ {9000};
    bool serialEnabled_ {false};
    std::string serialDevice_ {"/dev/ttyUSB0"};
    int serialBaudrate_ {115200};
    int storageQueueCapacity_ {256};
    std::string lastError_;
};

