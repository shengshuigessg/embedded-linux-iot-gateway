#pragma once

#include <atomic>
#include <string>
#include <functional>

struct Record;

// 串口输入事件循环（任务 04 的主链路）：
//   串口/PTY 字节流 -> LineFramer（分帧）-> RecordParser（校验）-> 输出 Record
//
// signalFd 由调用者持有。devicePath 为空时仅等待停止信号。
// 返回 0 表示收到停止信号或输入挂断，1 表示启动或运行错误。
using RecordSink = std::function<bool(Record)>;
enum class SerialState { Disabled, Waiting, Connected };
int runSerialInputLoop(const std::string& devicePath, int baudRate, int signalFd,
                       int storageFailureFd, bool reconnect, std::atomic<SerialState>& state,
                       const RecordSink& sink);
