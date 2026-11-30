#include "http/HttpServer.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxHeaders = 8192;
constexpr auto kIoTimeout = std::chrono::milliseconds(750);

enum class Wait { Ready, Timeout, Stopped };

Wait waitClient(int fd, short events, int stopFd, Clock::time_point deadline)
{
    while (true) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) return Wait::Timeout;
        pollfd fds[] = {{stopFd, POLLIN, 0}, {fd, events, 0}};
        const int count = ::poll(fds, 2, static_cast<int>(remaining));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0 || fds[0].revents != 0) return Wait::Stopped;
        return count == 0 ? Wait::Timeout : Wait::Ready;
    }
}

bool isToken(unsigned char ch)
{
    return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')
        || std::string_view("!#$%&'*+-.^_`|~").find(ch) != std::string_view::npos;
}

char lowerAscii(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
}

HttpResponse badRequest() { return {400, R"({"error":"bad_request"})"}; }

HttpResponse route(std::string_view headers, const HttpServer::Handler& handler)
{
    const auto lineEnd = headers.find("\r\n");
    if (lineEnd == std::string_view::npos) return badRequest();
    const auto line = headers.substr(0, lineEnd);
    const auto first = line.find(' ');
    if (first == std::string_view::npos) return badRequest();
    const auto second = line.find(' ', first + 1);
    if (second == std::string_view::npos) return badRequest();
    const auto method = line.substr(0, first);
    const auto path = line.substr(first + 1, second - first - 1);
    const auto version = line.substr(second + 1);
    if (method.empty() || !std::all_of(method.begin(), method.end(), isToken)
        || path.empty() || path.front() != '/'
        || !std::all_of(path.begin(), path.end(), [](unsigned char ch) { return ch > 32 && ch < 127; })
        || (version != "HTTP/1.1" && version != "HTTP/1.0")) return badRequest();

    headers.remove_prefix(lineEnd + 2);
    bool hasHost = false;
    bool hasLength = false;
    while (!headers.empty()) {
        const auto end = headers.find("\r\n");
        if (end == std::string_view::npos) return badRequest();
        const auto field = headers.substr(0, end);
        if (field.empty()) break;
        const auto colon = field.find(':');
        if (colon == std::string_view::npos || colon == 0
            || !std::all_of(field.begin(), field.begin() + colon, isToken)) return badRequest();
        auto value = field.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
        if (!std::all_of(value.begin(), value.end(), [](unsigned char ch) {
                return ch == '\t' || (ch >= 32 && ch != 127);
            })) return badRequest();
        std::string name(field.substr(0, colon));
        std::transform(name.begin(), name.end(), name.begin(), lowerAscii);
        if (name == "host") {
            if (hasHost || value.empty()) return badRequest();
            hasHost = true;
        } else if (name == "transfer-encoding") {
            return badRequest();
        } else if (name == "content-length") {
            if (hasLength || value != "0") return badRequest();
            hasLength = true;
        }
        headers.remove_prefix(end + 2);
    }
    if (version == "HTTP/1.1" && !hasHost) return badRequest();
    if (method != "GET") return {405, R"({"error":"method_not_allowed"})"};
    return handler(path);
}

const char* reason(int code)
{
    switch (code) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 431: return "Request Header Fields Too Large";
    case 503: return "Service Unavailable";
    default: return "Internal Server Error";
    }
}

void sendResponse(int fd, int stopFd, const HttpResponse& response)
{
    const std::string header = "HTTP/1.1 " + std::to_string(response.status) + " " + reason(response.status)
        + "\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Type: application/json\r\nContent-Length: "
        + std::to_string(response.body.size()) + (response.status == 405 ? "\r\nAllow: GET" : "") + "\r\n\r\n";
    const std::string message = header + response.body;
    std::size_t offset = 0;
    const auto deadline = Clock::now() + kIoTimeout;
    while (offset < message.size() && waitClient(fd, POLLOUT, stopFd, deadline) == Wait::Ready) {
        const auto count = ::send(fd, message.data() + offset, message.size() - offset, MSG_NOSIGNAL);
        if (count > 0) offset += static_cast<std::size_t>(count);
        else if (count == 0 || (errno != EINTR && errno != EAGAIN)) return;
    }
}

void handleClient(int fd, int stopFd, const HttpServer::Handler& handler)
{
    const auto deadline = Clock::now() + kIoTimeout;
    std::string headers;
    char bytes[1024];
    while (true) {
        const auto wait = waitClient(fd, POLLIN, stopFd, deadline);
        if (wait == Wait::Stopped) return;
        if (wait == Wait::Timeout) {
            sendResponse(fd, stopFd, {408, R"({"error":"request_timeout"})"});
            return;
        }
        const auto count = ::recv(fd, bytes, std::min(sizeof(bytes), kMaxHeaders - headers.size()), 0);
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (count <= 0) return;
        headers.append(bytes, static_cast<std::size_t>(count));
        const auto end = headers.find("\r\n\r\n");
        if (end != std::string::npos) {
            sendResponse(fd, stopFd, route(std::string_view(headers).substr(0, end + 4), handler));
            return;
        }
        if (headers.size() == kMaxHeaders) {
            sendResponse(fd, stopFd, {431, R"({"error":"headers_too_large"})"});
            return;
        }
    }
}

} // namespace

HttpServer::~HttpServer() { stop(); }

bool HttpServer::start(int port, Handler handler, std::string& error)
{
    UniqueFd listener(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!listener.valid()) {
        error = std::strerror(errno);
        return false;
    }
    const int reuse = 1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<unsigned short>(port));
    socklen_t size = sizeof(address);
    if (::setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0
        || ::bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0
        || ::listen(listener.get(), 8) < 0
        || ::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&address), &size) < 0) {
        error = std::strerror(errno);
        return false;
    }
    stopFd_.reset(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    if (!stopFd_.valid()) {
        error = std::strerror(errno);
        return false;
    }
    listener_ = std::move(listener);
    port_ = ntohs(address.sin_port);
    try {
        worker_ = std::thread(&HttpServer::run, this, std::move(handler));
    } catch (const std::system_error& ex) {
        error = ex.what();
        listener_.reset();
        stopFd_.reset();
        return false;
    }
    return true;
}

void HttpServer::stop()
{
    if (!worker_.joinable()) return;
    if (::eventfd_write(stopFd_.get(), 1) < 0) {
        while (errno == EINTR && ::eventfd_write(stopFd_.get(), 1) < 0) {}
    }
    worker_.join();
    listener_.reset();
    stopFd_.reset();
}

void HttpServer::run(Handler handler)
{
    while (true) {
        pollfd fds[] = {{stopFd_.get(), POLLIN, 0}, {listener_.get(), POLLIN, 0}};
        const int ready = ::poll(fds, 2, -1);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0 || fds[0].revents != 0 || (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))) return;
        if ((fds[1].revents & POLLIN) == 0) continue;
        UniqueFd client(::accept4(listener_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
        if (client.valid()) handleClient(client.get(), stopFd_.get(), handler);
        else if (errno != EINTR && errno != EAGAIN && errno != ECONNABORTED) return;
    }
}
