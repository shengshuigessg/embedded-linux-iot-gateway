#pragma once

#include <string>

struct IioConfig {
    bool enabled = false;
    std::string root = "/sys/bus/iio/devices";
    std::string deviceName;
    std::string sourceId = "iio_temp";
    int intervalMs = 2000;
};
