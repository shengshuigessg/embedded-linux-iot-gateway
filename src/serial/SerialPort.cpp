#include "serial/SerialPort.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

namespace {

std::string errnoText(const std::string& what, int code)
{
    return what + ": " + std::strerror(code);
}

// 波特率常量表：POSIX 用 Bxxxx 常量而不是数字。
// 真实 UART 需要它来设置分频；PTY 会忽略这个值（虚拟设备没有物理传输速率），
// 但同一段代码要能在两种设备上工作，所以照常设置。
bool baudToSpeed(int baudRate, speed_t& speed)
{
    switch (baudRate) {
    case 9600:
        speed = B9600;
        return true;
    case 19200:
        speed = B19200;
        return true;
    case 38400:
        speed = B38400;
        return true;
    case 57600:
        speed = B57600;
        return true;
    case 115200:
        speed = B115200;
        return true;
    case 230400:
        speed = B230400;
        return true;
    default:
        return false;
    }
}

} // namespace

bool SerialPort::supportsBaudRate(int baudRate) noexcept
{
    speed_t speed{};
    return baudToSpeed(baudRate, speed);
}

bool SerialPort::open(const std::string& devicePath, std::string& error)
{
    fd_.reset(::open(devicePath.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC));
    if (!fd_.valid()) {
        error = errnoText("open " + devicePath, errno);
        return false;
    }
    return true;
}

bool SerialPort::configureRaw(int baudRate, std::string& error)
{
    if (!fd_.valid()) {
        error = "configureRaw: device is not open";
        return false;
    }

    speed_t speed = B115200;
    if (!baudToSpeed(baudRate, speed)) {
        error = "unsupported baud rate: " + std::to_string(baudRate);
        return false;
    }

    termios settings {};
    if (::tcgetattr(fd_.get(), &settings) == -1) {
        error = errnoText("tcgetattr", errno);
        return false;
    }

    // cfmakeraw 一次性关掉"终端行规"里会篡改数据的全部行为：
    //   - ECHO   回显：否则设备发来的字节会被回显回去；
    //   - ICANON 规范模式：否则 read 要等到换行才返回；
    //   - ICRNL/INLCR/IGNCR 等 CR/LF 转换：否则 0x0D/0x0A 会被悄悄改写；
    //   - ISIG   信号字符：否则数据里的 Ctrl+C(0x03) 会变成 SIGINT；
    //   - IXON 软件流控：否则 ^S/^Q 会被当作暂停/恢复。
    // 一句话：raw 模式让 fd 退化成"纯字节管道"，收到什么就是什么。
    ::cfmakeraw(&settings);
    settings.c_iflag &= ~(IXON | IXOFF | IXANY);
    settings.c_cflag &= ~(CSIZE | PARENB | CSTOPB | CRTSCTS);
    settings.c_cflag |= CS8 | CLOCAL | CREAD;

    // VMIN=1 / VTIME=0：read 至少拿到 1 字节才返回。
    // 本程序 read 只在 poll 报告可读后调用、且 fd 非阻塞，
    // 这两个值主要影响真实串口的语义；显式写出便于对照。
    settings.c_cc[VMIN] = 1;
    settings.c_cc[VTIME] = 0;

    if (::cfsetispeed(&settings, speed) == -1 || ::cfsetospeed(&settings, speed) == -1) {
        error = errnoText("cfsetispeed/cfsetospeed", errno);
        return false;
    }

    // TCSANOW：立即生效，不清空输入缓冲。
    // 用 TCSAFLUSH 会丢掉"配置前已经到达"的字节——对"先启动发送端"的场景是坑。
    if (::tcsetattr(fd_.get(), TCSANOW, &settings) == -1) {
        error = errnoText("tcsetattr", errno);
        return false;
    }

    return true;
}

std::ptrdiff_t SerialPort::readSome(char* buffer, std::size_t capacity, std::string& error)
{
    while (true) {
        const ssize_t count = ::read(fd_.get(), buffer, capacity);
        if (count >= 0) {
            return static_cast<std::ptrdiff_t>(count);
        }
        if (errno == EINTR) {
            continue;  // 被信号打断：数据没丢，重试即可
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;  // 非阻塞 fd 暂无数据：不是错误
        }
        // Keep driver errors distinct from an ordinary non-blocking read.
        error = errnoText("read", errno);
        return -1;
    }
}
