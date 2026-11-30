#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

struct Record {
    int version = 0;
    std::string sourceId;
    long long seq = 0;
    double temperatureC = 0.0;
};

struct ReceivedSample {
    Record record;
    std::int64_t receivedAtMs = 0;
};

inline bool validSourceId(std::string_view value)
{
    return !value.empty() && value.size() <= 32 && std::all_of(value.begin(), value.end(), [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')
            || ch == '_' || ch == '-';
    });
}

inline bool validTemperature(double celsius)
{
    return std::isfinite(celsius) && celsius >= -40.0 && celsius <= 125.0;
}
