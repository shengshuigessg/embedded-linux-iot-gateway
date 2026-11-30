#pragma once

#include <unistd.h>

// RAII 管理文件描述符：fd 是"内核资源 + 一个整数句柄"，
// 用对象生命周期表达"谁负责关闭"，避免忘记 close / 重复 close。
//
// 为什么需要这个类（而不是到处手写 open/close）：
//   C++ 没有 finally，任何提前 return 或异常展开都可能跳过 close；
//   析构函数在作用域退出时必然执行，这是 RAII 的核心价值。
//
// 所有权规则：
//   - 禁止拷贝：两个对象不能拥有同一个 fd（否则必然 double-close）；
//   - 允许移动：所有权唯一转移，源对象置为 -1（失效但可安全析构）。
class UniqueFd {
public:
    UniqueFd() noexcept = default;

    explicit UniqueFd(int fd) noexcept : fd_(fd) {}

    ~UniqueFd()
    {
        reset();
    }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(other.release()) {}

    // 移动赋值必须先关闭自己原有的 fd：
    // 若直接覆盖 fd_，原资源就永久泄漏——这是 double-close 问题的镜像。
    UniqueFd& operator=(UniqueFd&& other) noexcept
    {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    int get() const noexcept { return fd_; }

    bool valid() const noexcept { return fd_ >= 0; }

    // 放弃所有权：调用方接手后必须自己 close。用于把 fd 交给某个 C 接口。
    int release() noexcept
    {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

    // 接管新 fd（默认 -1，即变为"空"），旧的 fd 会被关闭。
    void reset(int fd = -1) noexcept
    {
        if (fd == fd_) {
            return;
        }
        if (fd_ >= 0) {
            ::close(fd_);  // close 失败通常已无补救手段（Linux 上 fd 已释放），
                           // 且重试 close 可能关掉别人刚复用的 fd，所以不重试、不抛异常。
        }
        fd_ = fd;
    }

private:
    int fd_ {-1};
};
