// PTY 发送工具（任务 04）：在没有真实硬件时，用伪终端造一个"虚拟串口对"。
//
// 原理：
//   本工具持有 PTY 的 主端（master），网关程序打开 从端（slave，/dev/pts/N）。
//   主端写入的字节，从端原样读出（从端配置 raw 后行规不再篡改数据），
//   效果等价于"一根串口线 + 另一头连着个会发数据的设备"。
//
//   创建 PTY 的标准四步：
//     posix_openpt -> grantpt -> unlockpt -> ptsname
//   （也可以用 socat 造对：socat -d -d pty,raw,echo=0 pty,raw,echo=0；
//     本工具的好处是"场景可编程"：分片、坏帧、超长、主动断开都能演。）
//
// 用法：
//   pty_sender [--scenario good|fragmented|mixed|oversize|disconnect|idle]
//              [--wait-ms 3000] [--hold-ms 800]
//
// 典型流程（两个终端）：
//   终端 A: ./pty_sender --scenario mixed
//           slave path: /dev/pts/5        <- 拿到路径
//   终端 B: ./iot_gateway --serial /dev/pts/5
//
// 场景说明：
//   good        一次写入 3 条合法记录
//   fragmented  同样的字节流，逐字节 + 2ms 间隔发送（强制任意分片）
//   mixed       合法 / 坏 JSON / 超长 / 版本错误 混排
//   oversize    超长帧后紧跟合法帧（验证丢弃后恢复）
//   disconnect  发 2 条合法记录后关闭主端（模拟拔线，网关应清理退出）
//   idle        一个字节都不发（验证"无输入时也能被信号唤醒退出"）

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

#include "utils/UniqueFd.h"

namespace {

constexpr const char* kGood1 =
    "{\"v\":1,\"source_id\":\"sim_001\",\"seq\":1,\"temperature_c\":25.0}";
constexpr const char* kGood2 =
    "{\"v\":1,\"source_id\":\"sim_001\",\"seq\":2,\"temperature_c\":26.25}";
constexpr const char* kGood3 =
    "{\"v\":1,\"source_id\":\"sim_001\",\"seq\":3,\"temperature_c\":-10.5}";

void sleepMs(int milliseconds)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

bool parseDelay(std::string_view value, int& milliseconds)
{
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, milliseconds);
    return parsed.ec == std::errc{} && parsed.ptr == end && milliseconds >= 0;
}

bool writeAll(int fd, const std::string& data, std::string& error)
{
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t count = ::write(fd, data.data() + offset, data.size() - offset);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            error = std::string("write: ") + std::strerror(errno);
            return false;
        }
        if (count == 0) {
            error = "write made no progress";
            return false;
        }
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

bool writeBytewise(int fd, const std::string& data, std::string& error)
{
    for (const char ch : data) {
        if (!writeAll(fd, std::string(1, ch), error)) {
            return false;
        }
        sleepMs(2);  // 拉开间隔，让网关真的经历"一次只来 1 字节"
    }
    return true;
}

// 各场景的"数据脚本"——就是网关将会收到的字节流。
bool sendScenario(int fd, const std::string& scenario, std::string& error)
{
    const std::string oversize(600, 'x');  // 600 字节 > 512 上限，分帧层应整体丢弃

    if (scenario == "good") {
        return writeAll(fd, std::string(kGood1) + "\n" + kGood2 + "\n" + kGood3 + "\n", error);
    }
    if (scenario == "fragmented") {
        const std::string stream = std::string(kGood1) + "\n" + kGood2 + "\n" + kGood3 + "\n";
        return writeBytewise(fd, stream, error);
    }
    if (scenario == "mixed") {
        const std::string stream =
            std::string(kGood1) + "\n"                                      // 合法
            + "{\"v\":1,\n"                                                  // 坏 JSON（不完整）
            + oversize + "\n"                                                // 超长帧（分帧层丢弃）
            + "{\"v\":9,\"source_id\":\"sim_001\",\"seq\":9,\"temperature_c\":25.0}\n"  // 版本不支持
            + kGood2 + "\n"                                                  // 合法
            + kGood3 + "\n";                                                 // 合法
        return writeAll(fd, stream, error);
    }
    if (scenario == "oversize") {
        const std::string stream =
            std::string(kGood1) + "\n" + std::string(600, 'y') + "\n" + kGood2 + "\n";
        return writeAll(fd, stream, error);
    }
    if (scenario == "disconnect") {
        // 发两条后主动关闭主端：网关应排空数据、检测 POLLHUP、清理退出。
        return writeAll(fd, std::string(kGood1) + "\n" + kGood2 + "\n", error);
    }
    if (scenario == "idle") {
        return true;  // 什么都不发：验证"空闲也能被信号唤醒"
    }

    error = "unknown scenario: " + scenario;
    return false;
}

} // namespace

int main(int argc, char* argv[])
{
    std::string scenario = "good";
    int waitMs = 3000;  // 等网关打开从端的时间
    int holdMs = 800;   // 数据发完后，留给网关消费的时间，再关闭主端

    for (int index = 1; index < argc; ++index) {
        const std::string argument(argv[index]);
        if (argument == "--scenario" && index + 1 < argc) {
            scenario = argv[++index];
        } else if (argument == "--wait-ms" || argument == "--hold-ms") {
            int& delay = argument == "--wait-ms" ? waitMs : holdMs;
            if (index + 1 >= argc || !parseDelay(argv[++index], delay)) {
                std::cerr << argument << " requires a non-negative integer\n";
                return 2;
            }
        } else if (argument == "--help") {
            std::cout
                << "usage: pty_sender [--scenario good|fragmented|mixed|oversize|disconnect|idle]\n"
                << "                  [--wait-ms N] [--hold-ms N]\n";
            return 0;
        } else {
            std::cerr << "unknown option: " << argument << '\n';
            return 2;
        }
    }

    // 创建 PTY 主端。
    UniqueFd master(::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC));
    if (!master.valid()) {
        std::perror("posix_openpt");
        return 1;
    }
    if (::grantpt(master.get()) != 0 || ::unlockpt(master.get()) != 0) {
        std::perror("grantpt/unlockpt");
        return 1;
    }
    const char* slaveName = ::ptsname(master.get());
    if (slaveName == nullptr) {
        std::perror("ptsname");
        return 1;
    }

    std::cout << "slave path: " << slaveName << '\n' << std::flush;
    std::cout << "waiting " << waitMs << " ms for the reader to open it...\n" << std::flush;
    sleepMs(waitMs);

    std::string error;
    if (!sendScenario(master.get(), scenario, error)) {
        std::cerr << "send failed: " << error
                  << " (is the gateway running and opening " << slaveName << "?)\n";
        return 1;
    }
    std::cout << "scenario '" << scenario << "' sent\n" << std::flush;

    // 留一点时间给网关消费，然后关闭主端：
    // 从端会看到 POLLHUP —— 这正是"设备拔线/发送端退出"的模拟。
    sleepMs(holdMs);
    master.reset();
    std::cout << "master closed (simulated disconnect)\n";
    return 0;
}
