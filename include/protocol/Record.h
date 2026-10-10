#pragma once

#include <string>

struct Record {
    int version = 0;
    std::string sourceId;
    long long seq = 0;
    double temperatureC = 0.0;
};