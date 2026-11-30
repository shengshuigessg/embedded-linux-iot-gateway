#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <thread>

#include "utils/UniqueFd.h"

struct HttpResponse {
    int status;
    std::string body;
};

class HttpServer {
public:
    using Handler = std::function<HttpResponse(std::string_view)>;

    ~HttpServer();
    bool start(int port, Handler handler, std::string& error);
    void stop();
    int port() const noexcept { return port_; }

private:
    void run(Handler handler);

    UniqueFd listener_;
    UniqueFd stopFd_;
    std::thread worker_;
    int port_ = 0;
};
