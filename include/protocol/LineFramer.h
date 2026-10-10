#pragma once 

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

class LineFramer {
public:
    static constexpr std::size_t kMaxLineLength = 512;  // 见 protocol.md

    // 喂入任意分片的字节；每切出一条完整行就回调一次
    // 回调收到的行：不含 '\n'，且行尾 '\r' 已剥离
    void feed(std::string_view bytes,
              const std::function<void(const std::string&)>& onLine);

    // 只读访问器：当前缓冲区里暂存了多少字节（正在丢弃的超长帧内容不算）。
    // 存在的意义：测试可以断言"无论输入多长，暂存量始终不超过 512+1 字节"（任务 8）；
    // 正常调用路径用不到。
    std::size_t bufferedBytes() const { return buffer_.size(); }

private:
    std::string buffer_;
    bool discarding_ = false;   // 超长丢弃状态
};