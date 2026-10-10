#pragma once

#include <string>

#include "protocol/Record.h"

// RecordParser 只负责一件事：把"一条完整的行（不含行尾字符）"解析成 Record。
// - 不接触字节流/缓冲区（分帧是 LineFramer 的职责，两层互不越界）
// - 不接触串口、线程、数据库（验收第 3 条：解析器要保持"纯"）
//
// 校验规则全部以 docs/protocol.md 为准；
// 坏帧是预期内的正常流量，所以对外只用"返回值 + error 文本"报错，绝不抛异常。
class RecordParser {
public:
    // 解析成功：返回 true 并填充 record；
    // 解析失败：返回 false，并把"哪个字段为什么错"写入 error（便于日志与排查）。
    bool parse(const std::string& line, Record& record, std::string& error) const;
};
