# embedded-linux-iot-gateway

嵌入式 Linux IoT 网关（学习项目）：加载 JSON 配置、初始化 SQLite 数据库、记录运行日志，并支持命令行参数；后续将持续加入数据采集、协议解析与状态查询功能。

## 开发环境

开发与构建在 WSL2 的 Debian 13 中进行，Windows 11 作为宿主系统。

| 项目 | 值 |
| --- | --- |
| 宿主系统 | Windows 11 |
| 发行版 | Debian GNU/Linux 13 (trixie) / WSL2 |
| 内核 | 6.18.33.2-microsoft-standard-WSL2 |
| CPU 架构 | x86_64 |
| 编译器 | g++ 14.2.0 (Debian 14.2.0-19) |
| CMake / CTest | 3.31.6 |
| GNU Make | 4.4.1 |
| Ninja（备用生成器） | 1.12.1 |
| GDB | 16.3 |
| Git | 2.47.3 |

> 以上版本通过 `uname -m`、`uname -r`、`g++ --version` 等命令逐项核实；记录日期 2026-10-02。

## 依赖安装

Debian/Ubuntu 上安装编译工具与项目依赖：

```bash
sudo apt install -y g++ cmake libsqlite3-dev nlohmann-json3-dev
```

验证时实际安装的库版本：libsqlite3-dev 3.46.1、nlohmann-json3-dev 3.11.3。

## 构建

在项目根目录执行：

```bash
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Debug
cmake --build build-linux --parallel
```

验证结果（2026-10-02）：4 个源文件全部编译通过，链接生成 `build-linux/iot_gateway`；编译选项开启 `-Wall -Wextra -Wpedantic`，本次构建无警告、无错误。

## 运行

```bash
./build-linux/iot_gateway          # 使用默认配置运行，按 Ctrl+C 优雅停止
./build-linux/iot_gateway --help   # 查看全部命令行选项
```

验证结果：程序启动后加载 `config/gateway.json`、打开 `data/gateway.db`、进入运行状态；收到停止信号后关闭数据库并正常退出。日志同时打印到终端并写入 `logs/gateway.log`：

```text
2026-10-02 16:46:40 [INFO] gateway starting
2026-10-02 16:46:40 [INFO] configuration loaded: /mnt/e/CodexProjects/embedded-linux-iot-gateway/config/gateway.json
2026-10-02 16:46:40 [INFO] database opened: /mnt/e/CodexProjects/embedded-linux-iot-gateway/data/gateway.db
2026-10-02 16:46:40 [INFO] serial support disabled
2026-10-02 16:46:40 [INFO] gateway running; press Ctrl+C to stop
2026-10-02 16:46:44 [INFO] shutdown signal received
2026-10-02 16:46:44 [INFO] database closed
2026-10-02 16:46:44 [INFO] gateway stopped
```

常用参数：

| 参数 | 说明 |
| --- | --- |
| `--config <path>` | 指定配置文件路径（默认 `config/gateway.json`） |
| `--disable-serial` | 禁用串口支持 |
| `--help` | 显示帮助信息 |

## 测试

通过 CTest 运行，当前包含两个测试：

- `config_load`：单元测试（`tests/test_config.cpp`），验证 `Config::load` 在文件缺失时的行为——返回 `false`、记录错误信息、不破坏默认值
- `gateway_help`：集成测试，运行构建出的 `iot_gateway --help`，要求输出包含 `Usage:`

```bash
ctest --test-dir build-linux --output-on-failure
```

验证结果（2026-10-04）：2/2 通过；并做过破坏实验——故意反转一个断言后，`ctest` 报告失败并返回非零退出码，恢复后重新全部通过。

## 系统编程实验

学习阶段完成的系统编程练习程序（位于 `experiments/`，不属于网关本体功能）：

| 程序 | 内容 |
| --- | --- |
| `line_count.cpp` | 用系统调用 `open/read/close` 统计文件行数：打开、读取、关闭均有错误处理并返回非零退出码；循环读取以正确处理"请求量 ≠ 实际量" |
| `read_probe.cpp` | 短计数探针：缩小读缓冲区并打印每次 `read` 的返回值，观察实际读取量小于请求量的情形（文件尾块、管道数据不足） |
| `unique_fd.cpp` | 最小 RAII 包装 `UniqueFd`：禁止复制、支持移动（移动后源对象置空）、析构自动关闭 fd |

关键结论（练习中逐一验证）：

- 文件描述符是内核资源的句柄而非普通值：复制它不会复制资源，重复关闭是真实存在的风险
- `read` 只保证"不超过请求量"，返回当前实际可用的字节数；读满/读完必须靠循环
- RAII + 移动语义可以从结构上保证"一个 fd 只由一个对象负责关闭"（`strace -y -e trace=close` 可验证只关闭一次）
