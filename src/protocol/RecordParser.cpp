#include "protocol/RecordParser.h"

#include <limits>
#include <string>

#include <nlohmann/json.hpp>

// 实现说明（为什么这么写）：
//
// 1. 用 nlohmann 的"不抛异常"解析重载（parse 的第三参数为 false）：
//    坏帧是预期内的正常流量（验收第 4 条：错误数据不能中止后续处理），
//    不该让异常机制来承担"正常的错误分支"。
//
// 2. 后面所有取值路径也都设计成"不会抛"：
//      - v 只用数值比较（!= 1）和 dump()（拼错误信息用），不会抛；
//      - seq 先用数学比较挡掉超出 64 位有符号范围的极端值，再 get<long long>()；
//      - temperature 的 get<double>() 对任意 JSON 数字都是安全的。
//    因此 parse() 对外承诺：无论输入多恶意，都只会返回 true/false，
//    不会把任何异常抛给调用方（"绝不 crash"比"快速失败"更重要——这是一个网关的输入路径）。

namespace {

// source_id 的规则来自协议：长度 1-32，字符集 [A-Za-z0-9_-]
bool isValidSourceId(const std::string& value)
{
    if (value.empty() || value.size() > 32) {
        return false;
    }
    for (const char ch : value) {
        const bool allowed =
            (ch >= 'a' && ch <= 'z') ||
            (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') ||
            ch == '_' || ch == '-';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

} // namespace

bool RecordParser::parse(const std::string& line, Record& record, std::string& error) const
{
    // false 表示"解析失败时不要抛异常，返回一个 is_discarded() 为 true 的空值"
    const nlohmann::json document = nlohmann::json::parse(line, nullptr, false);
    if (document.is_discarded()) {
        error = "invalid JSON";
        return false;
    }
    if (!document.is_object()) {
        error = "frame is not a JSON object";
        return false;
    }

    // ---- v：必填、整数、必须等于 1 ----
    if (!document.contains("v")) {
        error = "missing field: v";
        return false;
    }
    const auto& versionValue = document.at("v");
    if (!versionValue.is_number_integer()) {
        // 严格类型：1.0 是浮点、不是整数，同样拒绝（协议要求"类型必须严格"）
        error = "field v must be an integer";
        return false;
    }
    if (versionValue != 1) {
        error = "unsupported protocol version: " + versionValue.dump();
        return false;
    }

    // ---- source_id：必填、字符串、1-32 个 [A-Za-z0-9_-] ----
    if (!document.contains("source_id")) {
        error = "missing field: source_id";
        return false;
    }
    const auto& sourceValue = document.at("source_id");
    if (!sourceValue.is_string()) {
        error = "field source_id must be a string";
        return false;
    }
    const std::string sourceId = sourceValue.get<std::string>();
    if (!isValidSourceId(sourceId)) {
        error = "invalid source_id (expected 1-32 chars of [A-Za-z0-9_-])";
        return false;
    }

    // ---- seq：必填、整数、>= 0 ----
    if (!document.contains("seq")) {
        error = "missing field: seq";
        return false;
    }
    const auto& seqValue = document.at("seq");
    if (!seqValue.is_number_integer()) {
        error = "field seq must be an integer";
        return false;
    }
    if (seqValue < 0) {
        error = "seq must be >= 0";
        return false;
    }
    // 防御性上限：JSON 的无符号整数可以到 2^64-1，超过 long long 时 get<>() 会抛异常；
    // 先用数学比较挡掉，保证这个函数里没有任何会抛异常的取值。
    if (seqValue > std::numeric_limits<long long>::max()) {
        error = "seq is out of supported range";
        return false;
    }
    const long long seq = seqValue.get<long long>();

    // ---- temperature_c：必填、数字（整数/浮点都接受）、[-40.0, 125.0] ----
    if (!document.contains("temperature_c")) {
        error = "missing field: temperature_c";
        return false;
    }
    const auto& temperatureValue = document.at("temperature_c");
    if (!temperatureValue.is_number()) {
        error = "field temperature_c must be a number";
        return false;
    }
    const double temperature = temperatureValue.get<double>();
    if (temperature < -40.0 || temperature > 125.0) {
        error = "temperature_c out of range [-40.0, 125.0]";
        return false;
    }

    // 未知字段：这里只读取已知字段，协议"忽略未知字段"的要求天然满足（向前兼容）。

    record.version = 1;
    record.sourceId = sourceId;
    record.seq = seq;
    record.temperatureC = temperature;
    return true;
}
