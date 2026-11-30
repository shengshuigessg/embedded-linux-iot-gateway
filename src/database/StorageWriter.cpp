#include "database/StorageWriter.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <system_error>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>

#include "database/Database.h"

namespace {
constexpr auto kDrainBudget = std::chrono::seconds(2);
}

StorageWriter::StorageWriter(std::size_t capacity) : capacity_(capacity) {}

StorageWriter::~StorageWriter()
{
    stop();
}

bool StorageWriter::start(const std::string& path)
{
    failureFd_.reset(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
    if (!failureFd_.valid()) {
        fail(std::string("eventfd: ") + std::strerror(errno));
        return false;
    }
    try {
        worker_ = std::thread(&StorageWriter::run, this, path);
    } catch (const std::system_error& error) {
        fail(error.what());
        return false;
    }

    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [this] { return initialized_ || stopping_; });
    return summary_.error.empty();
}

bool StorageWriter::submit(Sample sample)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return false;
        if (queue_.size() == capacity_) {
            ++summary_.rejected;
            return true;
        }
        queue_.push_back(std::move(sample));
        ++summary_.accepted;
        summary_.peak = std::max(summary_.peak, queue_.size());
    }
    changed_.notify_one();
    return true;
}

void StorageWriter::stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!stopping_) {
            stopping_ = true;
            drainUntil_ = Clock::now() + kDrainBudget;
        }
    }
    changed_.notify_all();
    if (worker_.joinable()) worker_.join();
}

StorageWriter::Summary StorageWriter::summary() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto snapshot = summary_;
    snapshot.depth = queue_.size();
    snapshot.capacity = capacity_;
    return snapshot;
}

void StorageWriter::fail(std::string message)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        summary_.error = std::move(message);
        summary_.abandoned += queue_.size();
        queue_.clear();
        stopping_ = true;
    }
    changed_.notify_all();
    if (failureFd_.valid()) {
        const std::uint64_t value = 1;
        while (::write(failureFd_.get(), &value, sizeof(value)) < 0 && errno == EINTR) {}
    }
}

void StorageWriter::run(const std::string& path)
{
    Database database;
    if (!database.open(path)) {
        fail("database open failed: " + database.lastError());
        return;
    }
    std::optional<Sample> persisted;
    if (!database.loadLatest(persisted)) {
        fail("latest sample initialization failed: " + database.lastError());
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        summary_.latest = std::move(persisted);
        initialized_ = true;
    }
    changed_.notify_all();

    while (true) {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        if (queue_.empty()) return;
        if (stopping_ && Clock::now() >= drainUntil_) {
            summary_.abandoned += queue_.size();
            queue_.clear();
            return;
        }
        Sample sample = std::move(queue_.front());
        queue_.pop_front();
        lock.unlock();

        if (!database.store(sample.record, sample.receivedAtMs)) {
            {
                std::lock_guard<std::mutex> statsLock(mutex_);
                ++summary_.failed;
            }
            fail("sample write failed: " + database.lastError());
            return;
        }

        std::lock_guard<std::mutex> statsLock(mutex_);
        ++summary_.committed;
        summary_.latest = std::move(sample);
    }
}
