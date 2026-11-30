# 本机软件验证方法

使用同一版 Release 程序先运行[软件故障矩阵](fault-matrix.md)，再运行两组性能和长稳测试。测试需要 Linux 的 PTY、`/proc`、Python 3 与 Python 的 SQLite 模块。Python 负载发生器仅使用标准库。网关写入 Linux 临时目录，结果写入指定输出目录。运行下一组同名长稳会重新生成进度文件，复测宜使用单独输出目录。

```sh
cmake -S . -B build-validation -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-validation --parallel
ctest --test-dir build-validation --output-on-failure
revision=$(git rev-parse HEAD)
python3 tools/measure_gateway.py performance --binary build-validation/iot_gateway \
  --config config/gateway.json --output build-validation/measurements --revision "$revision"
python3 tools/measure_gateway.py soak --seconds 900 --binary build-validation/iot_gateway \
  --config config/gateway.json --output build-validation/measurements --revision "$revision"
```

`performance` 分别运行 100、500、1,000 条/s，每档默认 5 秒、三轮。随后测量 50 条单请求在途延迟，并用两种队列容量做 4,096 条突发输入对照，各三轮。提交速率由单调时钟的首条发送到全部提交计算。延迟探针测量从写 PTY 前到本地 HTTP 读到该已提交序号的时间，含 HTTP 与轮询开销。网关终端输出重定向到 `/dev/null`，仍保留它的输出调用与数据库的实际提交行为。

`soak` 默认采用连续 900 秒、20 条/s 的 PTY 输入，约每 15 秒采集一次指标。要求所有记录提交、无拒绝或放弃、数据库完整且序号无重复。以预热后观测窗口为准，fd 差值最多为 2，RSS 变化跨度最多 8 MiB。这些是本项目的本机验收阈值。它记录了进程 CPU 时间、RSS、fd、队列、数据库及 WAL 大小。正式 24 小时长稳与上板验收另做。

报告 JSON 附二进制 SHA-256、基线提交、运行平台、单次台架测量和延迟原始值。现场测量应同时记录板卡、存储介质及负载，当前 PTY 结果只描述本机模拟路径。SQLite `quick_check` 在进程正常停止后运行。突发对照只改变队列容量，保持数据库持久化设置一致。
