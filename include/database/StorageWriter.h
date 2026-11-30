#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "protocol/Record.h"
#include "utils/UniqueFd.h"

class StorageWriter {
public:
    using Sample = ReceivedSample;

    struct Summary {
        std::size_t accepted = 0;
        std::size_t rejected = 0;
        std::size_t committed = 0;
        std::size_t failed = 0;
        std::size_t abandoned = 0;
        std::size_t peak = 0;
        std::size_t depth = 0;
        std::size_t capacity = 0;
        std::string error;
        std::optional<Sample> latest;
    };

    explicit StorageWriter(std::size_t capacity);
    ~StorageWriter();

    bool start(const std::string& path);
    // A full queue drops the newest sample and leaves the input loop running.
    bool submit(Sample sample);
    void stop();
    Summary summary() const;
    int failureFd() const noexcept { return failureFd_.get(); }

private:
    void run(const std::string& path);
    void fail(std::string message);

    using Clock = std::chrono::steady_clock;
    const std::size_t capacity_;
    UniqueFd failureFd_;
    std::thread worker_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Sample> queue_;
    Summary summary_;
    Clock::time_point drainUntil_{};
    bool initialized_ = false;
    bool stopping_ = false;
};
