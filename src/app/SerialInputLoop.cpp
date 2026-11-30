#include "app/SerialInputLoop.h"

#include <cerrno>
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

int runSerialInputLoop(const std::string& devicePath, int baudRate, int signalFd)
{
    SerialPort port;
    std::string error;
    if (!devicePath.empty()) {
        if (!port.open(devicePath, error)) {
            Logger::error("serial open failed: " + error);
            return 1;
        }
        if (!port.configureRaw(baudRate, error)) {
            Logger::error("serial configure failed: " + error);
            return 1;
        }
        Logger::info("serial opened and configured: " + devicePath);
    }

    LineFramer framer;
    const RecordParser parser;
    const auto onLine = [&parser](const std::string& line) {
        Record record;
        std::string parseError;
        if (!parser.parse(line, record, parseError)) {
            Logger::warn("frame rejected: " + parseError);
            return;
        }
        std::cout << "record: source=" << record.sourceId
                  << " seq=" << record.seq
                  << " temperature_c=" << record.temperatureC << std::endl;
    };

    while (true) {
        // poll ignores negative descriptors when serial input is disabled.
        pollfd fds[] = {{signalFd, POLLIN, 0}, {port.fd(), POLLIN, 0}};
        if (::poll(fds, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            Logger::error(std::string("poll failed: ") + std::strerror(errno));
            return 1;
        }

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

        const short events = fds[1].revents;
        if ((events & POLLNVAL) != 0 || ((events & POLLERR) != 0 && (events & POLLHUP) == 0)) {
            Logger::error("serial polling error (revents=" + std::to_string(events) + ")");
            return 1;
        }

        char buffer[256];
        if ((events & POLLHUP) != 0) {
            // Deliver bytes the driver still makes available. Any final partial line dies with the framer.
            for (auto count = port.readSome(buffer, sizeof(buffer), error); count > 0;
                 count = port.readSome(buffer, sizeof(buffer), error)) {
                framer.feed(std::string_view(buffer, static_cast<std::size_t>(count)), onLine);
            }
            Logger::warn("serial input disconnected");
            return 0;
        }
        if ((events & POLLIN) == 0) {
            continue;
        }
        const auto count = port.readSome(buffer, sizeof(buffer), error);
        if (count < 0) {
            Logger::error("serial read failed: " + error);
            return 1;
        }
        if (count > 0) {
            framer.feed(std::string_view(buffer, static_cast<std::size_t>(count)), onLine);
        }
    }
}
