# Embedded Linux IoT Gateway

一个使用 C++17 开发的 Linux 网关学习项目。目前可以从串口或 PTY 接收温度记录，按行分帧、校验 JSON 并输出有效记录。程序启动时会打开 SQLite 并创建表，当前采样输出仍在终端。

## 构建与测试

在 Linux 或 Windows 的 WSL2 中打开仓库。Debian 和 Ubuntu 可通过以下命令安装依赖：

```bash
sudo apt-get update
sudo apt-get install -y g++ cmake libsqlite3-dev nlohmann-json3-dev python3
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build-linux --parallel
ctest --test-dir build-linux --output-on-failure
```

Python 仅用于集成测试，使用标准库。只构建应用和发送工具时可设置 `-DBUILD_TESTING=OFF`。

| CTest 条目 | 验证内容 |
| --- | --- |
| `config_load` | 配置缺失、错误信息与初始默认值 |
| `gateway_help` | 帮助入口 |
| `protocol_tests` | 分帧、类型和范围校验、坏帧恢复、序号边界 |
| `gateway_cli` | 波特率参数整串解析与 JSON 整数范围 |
| `gateway_pty` | PTY 参数、拆分写入、多帧、错误输入、断开及半帧丢弃 |
| `gateway_shutdown` | 空闲串口上的 SIGINT／SIGTERM，以及禁用串口时的退出 |

单独运行串口和退出测试：

```bash
bash scripts/verify_serial.sh
# 也可以传入自定义构建目录
bash scripts/verify_serial.sh ./build-linux
```

诊断构建使用独立目录：

```bash
cmake -S . -B build-sanitized -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DGATEWAY_SANITIZERS=ON
cmake --build build-sanitized --parallel
ctest --test-dir build-sanitized --output-on-failure
```

仓库中的 Linux CI 工作流在 GitHub 的 push 和 pull request 事件上执行普通构建与 CTest。

## 运行

默认配置禁用串口。直接启动可以检查配置、日志、数据库初始化和信号退出：

```bash
./build-linux/iot_gateway
./build-linux/iot_gateway --help
```

无硬件演示时，在两个终端的仓库根目录分别运行：

```bash
# 终端 A：发布从端路径并等待网关启动
./build-linux/pty_sender --scenario mixed --wait-ms 10000

# 终端 B：使用终端 A 打印的实际路径
./build-linux/iot_gateway --serial /dev/pts/5 --baud 115200
```

网关打印 `record: source=... seq=... temperature_c=...`。发送工具退出后，网关检测到 PTY 挂断并退出。`pty_sender --help` 可以查看演示场景。

| 参数 | 作用 |
| --- | --- |
| `--config <path>` | 选择配置文件，默认 `config/gateway.json` |
| `--serial <path>` | 启用串口并覆盖设备路径 |
| `--baud <rate>` | 覆盖波特率，设备适配层支持 `9600`、`19200`、`38400`、`57600`、`115200`、`230400` |
| `--disable-serial` | 禁用串口，优先于 `--serial` |

默认配置的运行数据位于 `data/gateway.db`，日志位于 `logs/gateway.log`。`http`、`tcp` 和 `sensor.interval` 是后续扩展的配置项，当前没有对应运行服务。

## 项目资料

- [软件进度与下一阶段验收](docs/software-status.md)
- [温度记录协议 v1](docs/protocol.md)
- [串口输入链路与 PTY 验证边界](docs/serial-input.md)

本地 `experiments/` 保存文件 I/O、短读和 fd 所有权练习。它属于个人实验目录，正式网关使用 `include/utils/UniqueFd.h` 中的实现。
