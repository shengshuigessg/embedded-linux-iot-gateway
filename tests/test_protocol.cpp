// test_protocol.cpp —— 协议层回归测试：LineFramer（分帧）+ RecordParser（校验）
//
// 对照任务 03 的验收条件：
//   1. 任意分片喂入，结果一致            -> F1 / F3 / E1 / E2
//   2. 一次多条记录能正确切分             -> F1 / E1
//   3. 解析器不依赖任何 IO               -> 源码审查（grep src/protocol、include/protocol）
//   4. 坏帧不中止处理，后续帧照常解析      -> F4 / E2
//
// 结构：F 组测分帧、P 组测解析、E 组端到端；风格与 test_config.cpp 一致（无框架、计数 + 退出码）。

#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "protocol/LineFramer.h"
#include "protocol/Record.h"
#include "protocol/RecordParser.h"

int failureCount = 0;

void check(bool condition, const std::string& name) {
    if(!condition) {
        std::cerr << "Test failed: " << name << std::endl;
        ++failureCount;
    }
}

namespace {

// ---------- 测试数据 ----------
const std::string kGood1 = "{\"v\":1,\"source_id\":\"sim_001\",\"seq\":1,\"temperature_c\":25.0}";
const std::string kGood2 = "{\"v\":1,\"source_id\":\"sim_001\",\"seq\":2,\"temperature_c\":26.25}";
const std::string kGood3 = "{\"v\":1,\"source_id\":\"rpi-01\",\"seq\":3,\"temperature_c\":-10.5}";

// ---------- 通用工具 ----------

// 安全取行：下标越界时返回空串，避免断言失败后继续访问导致测试程序自己崩溃
const std::string& at(const std::vector<std::string>& lines, std::size_t index) {
    static const std::string kEmpty;
    return index < lines.size() ? lines[index] : kEmpty;
}

// 一次性喂入全部字节，收集切出的行
std::vector<std::string> frameWhole(const std::string& bytes) {
    LineFramer framer;
    std::vector<std::string> lines;
    framer.feed(bytes, [&lines](const std::string& line) { lines.push_back(line); });
    return lines;
}

// 逐字节喂入（"任意分片"的极端情形），收集切出的行
std::vector<std::string> frameBytewise(const std::string& bytes) {
    LineFramer framer;
    std::vector<std::string> lines;
    for (const char ch : bytes) {
        framer.feed(std::string_view(&ch, 1),
                    [&lines](const std::string& line) { lines.push_back(line); });
    }
    return lines;
}

// 把若干行解析成记录：坏帧直接跳过（模拟网关"坏帧不中止处理"的行为）
std::vector<Record> parseAll(const std::vector<std::string>& lines, const RecordParser& parser) {
    std::vector<Record> records;
    Record record;
    std::string error;
    for (const std::string& line : lines) {
        if (parser.parse(line, record, error)) {
            records.push_back(record);
        }
    }
    return records;
}

// 逐字段比较（能指出哪里不一致；不依赖 operator== 的聚合语义）
bool sameRecord(const Record& a, const Record& b) {
    return a.version == b.version && a.sourceId == b.sourceId
        && a.seq == b.seq && a.temperatureC == b.temperatureC;
}

bool sameRecords(const std::vector<Record>& a, const std::vector<Record>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!sameRecord(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

} // namespace

int main() {
    // ============================== F 组：分帧 ==============================

    // F1 任意分片不变性：完整喂入与逐字节喂入结果一致（验收 1 + 2）
    {
        const std::string stream = kGood1 + "\n" + kGood2 + "\n";
        const std::vector<std::string> whole = frameWhole(stream);
        const std::vector<std::string> bytewise = frameBytewise(stream);
        check(whole.size() == 2, "F1: two records are cut out");
        check(whole == bytewise, "F1: whole vs byte-by-byte identical");
        check(at(whole, 0) == kGood1 && at(whole, 1) == kGood2, "F1: line contents correct");
    }

    // F2 CRLF 剥 '\r'；空行（含 "\r\n"）跳过
    {
        const std::vector<std::string> lines = frameWhole("a\r\n\r\nb\n\nc\n");
        check(lines.size() == 3, "F2: empty lines skipped");
        check(at(lines, 0) == "a" && at(lines, 1) == "b" && at(lines, 2) == "c",
              "F2: CRLF stripped");
    }

    // F3 帧切在任意位置：分多次 feed 也要拼出完整行；未完成的行不回调
    {
        LineFramer framer;
        std::vector<std::string> lines;
        const auto collect = [&lines](const std::string& line) { lines.push_back(line); };
        framer.feed("{\"v\":1,\"source_id\":\"sim", collect);
        check(lines.empty(), "F3: partial frame emits nothing");
        framer.feed("_001\",\"seq\":1,\"temperature_c\":25.0}", collect);
        check(lines.empty(), "F3: still nothing without a newline");
        framer.feed("\n", collect);
        check(lines.size() == 1 && at(lines, 0) == kGood1, "F3: split frame reassembled");
    }

    // F4 超长帧被整体丢弃，前后正常帧不受影响（任务 9）
    {
        const std::string long1(LineFramer::kMaxLineLength + 1, 'x');  // 513，刚越界
        const std::string long2(64 * 1024, 'y');                       // 64 KiB，远超
        const std::vector<std::string> lines =
            frameWhole("before\n" + long2 + "\n" + long1 + "\n" + "after\n");
        check(lines.size() == 2 && at(lines, 0) == "before" && at(lines, 1) == "after",
              "F4: oversize frames discarded, neighbors unaffected");
    }

    // F5 边界值：512 字节（LF / CRLF 两种行尾）接受；513 字节（LF / CRLF）丢弃
    {
        const std::string content512(LineFramer::kMaxLineLength, 'a');
        const std::string content513(LineFramer::kMaxLineLength + 1, 'b');
        std::string stream = content512 + "\n";     // 512 + LF -> 接受
        stream += content512 + "\r\n";              // 512 + CRLF -> 接受
        stream += content513 + "\n";                // 513 + LF -> 丢弃
        stream += content513 + "\r\n";              // 513 + CRLF -> 丢弃
        stream += "ok\n";
        const std::vector<std::string> lines = frameWhole(stream);
        check(lines.size() == 3, "F5: exactly 512 accepted, 513 discarded");
        check(at(lines, 0) == content512 && at(lines, 1) == content512 && at(lines, 2) == "ok",
              "F5: accepted lines delivered intact");
    }

    // F6 缓冲上界：无论输入多长，暂存量不超过 512+1 字节（任务 8，借 bufferedBytes() 访问器）
    {
        LineFramer framer;
        int emitted = 0;
        const auto sink = [&emitted](const std::string&) { ++emitted; };

        // 先喂 512 字节（尚未越界）：必须暂存等换行，不能提前回调
        framer.feed(std::string(LineFramer::kMaxLineLength, 'q'), sink);
        check(framer.bufferedBytes() == LineFramer::kMaxLineLength,
              "F6: 512 bytes are held waiting for newline");
        check(emitted == 0, "F6: no callback yet");

        // 继续喂大量无换行垃圾：缓冲必须被丢弃，不得继续增长
        bool boundHeld = true;
        const std::string junk(4096, 'z');
        for (int i = 0; i < 64; ++i) {  // 累计 256 KiB
            framer.feed(junk, sink);
            if (framer.bufferedBytes() > LineFramer::kMaxLineLength + 1) {
                boundHeld = false;
            }
        }
        check(boundHeld, "F6: buffer never exceeds 513 bytes");
        check(emitted == 0, "F6: junk input emits nothing");

        // 换行结束丢弃状态后，分帧器恢复正常工作
        std::vector<std::string> lines;
        framer.feed("\n", [&lines](const std::string& line) { lines.push_back(line); });
        framer.feed("ok\n", [&lines](const std::string& line) { lines.push_back(line); });
        check(lines.size() == 1 && at(lines, 0) == "ok", "F6: framer recovers after discard");
    }

    // ============================ P 组：字段校验 ============================

    RecordParser parser;
    Record record;
    std::string error;

    const auto accept = [&](const std::string& line, const std::string& name) {
        record = Record{};
        error.clear();
        const bool accepted = parser.parse(line, record, error);
        check(accepted, "accept: " + name);
    };
    const auto reject = [&](const std::string& line, const std::string& name) {
        record = Record{};
        error.clear();
        const bool accepted = parser.parse(line, record, error);
        check(!accepted && !error.empty(), "reject: " + name);
    };

    // P1 协议示例：接受 + 字段逐一核对
    accept(kGood1, "protocol example");
    check(record.version == 1 && record.sourceId == "sim_001"
              && record.seq == 1 && record.temperatureC == 25.0,
          "P1: parsed fields match the frame");

    // P2 非法 JSON / 非对象一律拒绝
    reject("", "empty line");
    reject("{", "truncated JSON");
    reject("not json at all", "plain text");
    reject("null", "null");
    reject("[1,2,3]", "array");
    reject("123", "bare number");

    // P3 版本号：必填、整数、必须为 1
    reject("{\"source_id\":\"a\",\"seq\":1,\"temperature_c\":25.0}", "missing v");
    reject("{\"v\":2,\"source_id\":\"a\",\"seq\":1,\"temperature_c\":25.0}", "v=2");
    reject("{\"v\":1.0,\"source_id\":\"a\",\"seq\":1,\"temperature_c\":25.0}", "v=1.0 (float)");
    reject("{\"v\":\"1\",\"source_id\":\"a\",\"seq\":1,\"temperature_c\":25.0}", "v as string");

    // P4 缺必填字段
    reject("{\"v\":1,\"seq\":1,\"temperature_c\":25.0}", "missing source_id");
    reject("{\"v\":1,\"source_id\":\"a\",\"temperature_c\":25.0}", "missing seq");
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":1}", "missing temperature_c");

    // P5 类型严格（不做隐式转换）
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":\"1\",\"temperature_c\":25.0}", "seq as string");
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":1.5,\"temperature_c\":25.0}", "seq=1.5");
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":1,\"temperature_c\":\"25.0\"}",
           "temperature as string");

    // P6 范围：seq>=0；温度 [-40.0, 125.0]（含边界值接受）
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":-1,\"temperature_c\":25.0}", "seq=-1");
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":1,\"temperature_c\":-40.1}", "temperature=-40.1");
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":1,\"temperature_c\":125.1}", "temperature=125.1");
    accept("{\"v\":1,\"source_id\":\"a\",\"seq\":0,\"temperature_c\":-40.0}",
           "seq=0, temperature=-40.0 (lower boundary)");
    accept("{\"v\":1,\"source_id\":\"a\",\"seq\":1,\"temperature_c\":125}",
           "temperature=125 (upper boundary, integer)");

    // P7 source_id：1-32 个 [A-Za-z0-9_-]
    reject("{\"v\":1,\"source_id\":\"\",\"seq\":1,\"temperature_c\":25.0}", "empty source_id");
    reject("{\"v\":1,\"source_id\":\"a b\",\"seq\":1,\"temperature_c\":25.0}",
           "source_id with space");
    reject("{\"v\":1,\"source_id\":\"bad$\",\"seq\":1,\"temperature_c\":25.0}",
           "source_id with bad char");
    reject("{\"v\":1,\"source_id\":\"" + std::string(33, 'a') + "\",\"seq\":1,\"temperature_c\":25.0}",
           "source_id 33 chars");
    accept("{\"v\":1,\"source_id\":\"" + std::string(32, 'a') + "\",\"seq\":1,\"temperature_c\":25.0}",
           "source_id 32 chars");
    accept("{\"v\":1,\"source_id\":\"A_b-9Z\",\"seq\":1,\"temperature_c\":25.0}",
           "source_id full charset");

    // P8 未知字段忽略（向前兼容）
    accept("{\"v\":1,\"source_id\":\"a\",\"seq\":1,\"temperature_c\":25.0,\"extra\":{\"x\":true}}",
           "unknown field ignored");

    // P9 极端数值：拒绝且不崩溃（大量值/超大值）
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":18446744073709551615,\"temperature_c\":25.0}",
           "seq=2^64-1");
    reject("{\"v\":1,\"source_id\":\"a\",\"seq\":9223372036854775808,\"temperature_c\":25.0}",
           "seq=2^63");
    accept("{\"v\":1,\"source_id\":\"a\",\"seq\":9223372036854775807,\"temperature_c\":25.0}",
           "seq=2^63-1");
    check(record.seq == 9223372036854775807LL, "P9: max seq decoded without truncation");
    reject("{\"v\":999999999999,\"source_id\":\"a\",\"seq\":1,\"temperature_c\":25.0}",
           "huge v");

    // ============================== E 组：端到端 ==============================

    // E1 多记录流：完整 vs 逐字节，解析出的记录必须完全一致（验收 1 + 2）
    {
        const std::string stream = kGood1 + "\n" + kGood2 + "\n" + kGood3 + "\n";
        const std::vector<Record> whole = parseAll(frameWhole(stream), parser);
        const std::vector<Record> bytewise = parseAll(frameBytewise(stream), parser);
        check(whole.size() == 3, "E1: three records parsed");
        check(sameRecords(whole, bytewise), "E1: whole vs byte-by-byte identical records");
    }

    // E2 坏帧混排不中止处理：坏 JSON / 超长 / 版本错误 前后，好帧全部解析成功（验收 4 + 任务 9）
    {
        const std::string stream =
            kGood1 + "\n"                                                             // 正常
            + "{\"v\":1,\n"                                                           // 坏 JSON
            + std::string(LineFramer::kMaxLineLength * 2, 'x') + "\n"                 // 超长，分帧层丢弃
            + "{\"v\":9,\"source_id\":\"sim_001\",\"seq\":9,\"temperature_c\":25.0}\n" // 版本不支持
            + kGood2 + "\n"
            + kGood3 + "\n";
        const std::vector<Record> whole = parseAll(frameWhole(stream), parser);
        const std::vector<Record> bytewise = parseAll(frameBytewise(stream), parser);
        check(whole.size() == 3, "E2: good frames before/after bad ones all parsed");
        check(whole.size() == 3 && whole[0].seq == 1 && whole[1].seq == 2 && whole[2].seq == 3,
              "E2: order preserved");
        check(sameRecords(whole, bytewise), "E2: whole vs byte-by-byte identical records");
    }

    if (failureCount == 0) {
        return EXIT_SUCCESS;
    }
    return EXIT_FAILURE;
}
