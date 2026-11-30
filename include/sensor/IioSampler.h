#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

#include "app/SerialInputLoop.h"
#include "config/IioConfig.h"

enum class IioState { Disabled, Waiting, Ready, Error };

struct IioStatus {
    std::atomic<IioState> state{IioState::Disabled};
    std::atomic<std::uint64_t> readErrors{0};
    std::atomic<std::int64_t> lastReadAtMs{0};
};

class IioSampler {
public:
    ~IioSampler();
    bool start(IioConfig config, RecordSink sink, std::string& error);
    void stop();
    const IioStatus& status() const noexcept { return status_; }

private:
    void run(IioConfig config, RecordSink sink);

    IioStatus status_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread worker_;
};
