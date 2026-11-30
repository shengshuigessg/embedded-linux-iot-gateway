#pragma once

#include <cstddef>
#include <string>

#include "utils/UniqueFd.h"

// 串口适配层：只负责"打开设备 + 配置终端 + 读一段字节"。
// 它不认识 JSON、不做分帧、不碰数据库——与 LineFramer / RecordParser 各管一层。
//
// 为什么单独一层：
//   真实串口（/dev/ttyUSB0、/dev/ttyAMA0）和虚拟串口（PTY）在用户态都是
//   "一个 fd + termios 配置 + read/poll"，把差异关在这个类里，
//   上层事件循环对"数据从哪来"完全无感。
class SerialPort {
public:
    SerialPort() = default;
    static bool supportsBaudRate(int baudRate) noexcept;

    // 以 O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC 打开设备：
    //   - O_NOCTTY：不要把串口设成进程的"控制终端"——
    //     否则设备上的 Ctrl+C 等字符会变成发给本进程的信号，行为不可控；
    //   - O_NONBLOCK：open 不因等待载波而阻塞；read 无数据立即返回 EAGAIN,
    //     "什么时候读"由 poll 决定，而不是靠 read 自身阻塞；
    //   - O_CLOEXEC：如果将来 exec 子进程，这个 fd 不会被继承（防泄漏）。
    bool open(const std::string& devicePath, std::string& error);

    // 配置为 raw 模式（cfmakeraw + 波特率 + CLOCAL|CREAD + VMIN/VTIME）。
    bool configureRaw(int baudRate, std::string& error);

    // 读一段数据（短读是流的常态，不是错误）：
    //   >0  实际读到的字节数（可能小于 capacity）；
    //    0  暂无字节，可能是 read 返回 0 或 EAGAIN；
    //   -1  读取出错，error 包含原因。上层结合 poll 事件判断挂断。
    std::ptrdiff_t readSome(char* buffer, std::size_t capacity, std::string& error);

    bool isOpen() const noexcept { return fd_.valid(); }
    int fd() const noexcept { return fd_.get(); }
    void close() noexcept { fd_.reset(); }

private:
    UniqueFd fd_;
};
