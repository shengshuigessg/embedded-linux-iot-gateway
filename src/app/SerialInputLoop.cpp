#include "app/SerialInputLoop.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <string_view>
#include <sys/signalfd.h>
#include <unistd.h>

#include "protocol/LineFramer.h"
#include "protocol/Record.h"
#include "protocol/RecordParser.h"
#include "serial/SerialPort.h"
#include "utils/Logger.h"

int runSerialInputLoop(const std::string& devicePath, int baudRate, int signalFd,
                       int storageFailureFd, bool reconnect, std::atomic<SerialState>& state,
                       const RecordSink& sink)
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    SerialPort port;
    std::string error;
    const bool serialEnabled = !devicePath.empty();
    if (serialEnabled && !SerialPort::supportsBaudRate(baudRate)) {
        Logger::error("unsupported baud rate: " + std::to_string(baudRate));
        return 1;
    }
    constexpr auto kFirstRetry = 100ms;
    constexpr auto kMaxRetry = 2000ms;
    auto retryDelay = kFirstRetry;
    auto nextAttempt = Clock::now();

    LineFramer framer;
    const RecordParser parser;
    bool sinkFailed = false;
    const auto onLine = [&](const std::string& line) {
        if (sinkFailed) return;
        Record record;
        std::string parseError;
        if (!parser.parse(line, record, parseError)) {
            Logger::warn("frame rejected: " + parseError);
            return;
        }
        if (!sink(record)) {
            sinkFailed = true;
            return;
        }
        std::cout << "record: source=" << record.sourceId
                  << " seq=" << record.seq
                  << " temperature_c=" << record.temperatureC << std::endl;
    };

    const auto scheduleRetry = [&](const std::string& reason) {
        state.store(SerialState::Waiting);
        port.close();
        framer = LineFramer{};
        nextAttempt = Clock::now() + retryDelay;
        Logger::warn(reason + "; retry in " + std::to_string(retryDelay.count()) + " ms");
        retryDelay = std::min(retryDelay * 2, kMaxRetry);
    };

    while (true) {
        int timeout = -1;
        if (serialEnabled && !port.isOpen()) {
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(nextAttempt - Clock::now());
            timeout = static_cast<int>(std::max(remaining, 0ms).count());
        }
        // poll ignores negative descriptors when serial input is disabled.
        pollfd fds[] = {{signalFd, POLLIN, 0}, {port.fd(), POLLIN, 0},
                        {storageFailureFd, POLLIN, 0}};
        const int ready = ::poll(fds, 3, timeout);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            Logger::error(std::string("poll failed: ") + std::strerror(errno));
            return 1;
        }

        if (fds[2].revents != 0) return 1;

        const short signalEvents = fds[0].revents;
        if ((signalEvents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            Logger::error("shutdown signal descriptor is unavailable");
            return 1;
        }
        if ((signalEvents & POLLIN) != 0) {
            signalfd_siginfo signalInfo{};
            const ssize_t count = ::read(signalFd, &signalInfo, sizeof(signalInfo));
            if (count == static_cast<ssize_t>(sizeof(signalInfo))) {
                Logger::info("shutdown signal received: " + std::to_string(signalInfo.ssi_signo));
                return 0;
            }
            if (count >= 0 || (errno != EINTR && errno != EAGAIN)) {
                Logger::error("could not read shutdown signal");
                return 1;
            }
        }

        if (ready == 0 && serialEnabled && !port.isOpen()) {
            if (port.open(devicePath, error) && port.configureRaw(baudRate, error)) {
                state.store(SerialState::Connected);
                Logger::info("serial opened and configured: " + devicePath);
                retryDelay = kFirstRetry;
            } else if (reconnect) {
                scheduleRetry("serial connection failed: " + error);
            } else {
                Logger::error("serial connection failed: " + error);
                return 1;
            }
            continue;
        }

        const short events = fds[1].revents;
        if ((events & POLLNVAL) != 0) {
            Logger::error("serial polling error (revents=" + std::to_string(events) + ")");
            return 1;
        }

        char buffer[256];
        if ((events & POLLHUP) != 0) {
            // Deliver bytes the driver still makes available. Any final partial line dies with the framer.
            for (auto count = port.readSome(buffer, sizeof(buffer), error); count > 0;
                 count = port.readSome(buffer, sizeof(buffer), error)) {
                framer.feed(std::string_view(buffer, static_cast<std::size_t>(count)), onLine);
                if (sinkFailed) return 1;
            }
            if (!reconnect) {
                state.store(SerialState::Waiting);
                Logger::warn("serial input disconnected");
                return 0;
            }
            scheduleRetry("serial input disconnected");
            continue;
        }
        if ((events & POLLERR) != 0) {
            if (reconnect) {
                scheduleRetry("serial polling error");
                continue;
            }
            Logger::error("serial polling error");
            return 1;
        }
        if ((events & POLLIN) == 0) {
            continue;
        }
        const auto count = port.readSome(buffer, sizeof(buffer), error);
        if (count < 0) {
            if (reconnect) {
                scheduleRetry("serial read failed: " + error);
                continue;
            }
            Logger::error("serial read failed: " + error);
            return 1;
        }
        if (count > 0) {
            framer.feed(std::string_view(buffer, static_cast<std::size_t>(count)), onLine);
            if (sinkFailed) return 1;
        }
    }
}
