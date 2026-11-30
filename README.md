# Embedded Linux IoT Gateway

一个使用 C++17 开发的 Linux 网关学习项目。网关从串口、PTY 或 Linux IIO 获取温度记录，由单独线程写入 SQLite。可启用回环 HTTP 服务查询健康状态和最新已提交采样。串口支持退避重连。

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
| `gateway_storage` | 采样入库、队列满、数据库锁、启动失败和带积压退出 |
| `gateway_reconnect` | 重连、连接间半帧隔离、fd 数量和退避期间退出 |
| `gateway_http` | 本地 HTTP、最新提交边界、空库、过期、重启、请求边界和退出 |
| `gateway_iio` | 模拟 sysfs 的温度换算、错误、恢复、并行串口和退出 |
| `gateway_deployment` | 安装布局、保留配置、安装后采样查询与重启恢复 |
| `fault_*` | 逐字节输入、受控容量不足、持续输入退出和异常终止恢复 |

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
./build-linux/iot_gateway --serial /dev/pts/5 --baud 115200 --exit-on-disconnect
```

网关打印 `record: source=... seq=... temperature_c=...`，表示该帧通过协议校验。真正落库以退出摘要的 `committed` 和 `sensor_samples` 查询为准。发送工具退出后，这次演示会结束网关运行。平时省略 `--exit-on-disconnect`，网关会持续尝试重新打开相同设备路径，直到收到停止信号。

| 参数 | 作用 |
| --- | --- |
| `--config <path>` | 选择配置文件，默认 `config/gateway.json` |
| `--serial <path>` | 启用串口并覆盖设备路径 |
| `--baud <rate>` | 覆盖波特率，设备适配层支持 `9600`、`19200`、`38400`、`57600`、`115200`、`230400` |
| `--disable-serial` | 禁用串口，优先于 `--serial` |
| `--exit-on-disconnect` | 挂断时退出，适用于一次性 PTY 演示 |

默认配置的运行数据位于 `data/gateway.db`，日志位于 `logs/gateway.log`。`storage.queue_capacity` 默认 256，队列满时拒绝新记录。将 `http.enabled` 设置为 `true` 可启用本地查询，将 `iio.enabled` 设置为 `true` 可启用已配置的 IIO 设备。`tcp` 和旧的 `sensor.interval` 为保留配置。

## 项目资料

- [软件进度与下一阶段验收](docs/software-status.md)
- [阶段二线程所有权、数据表与故障验收](docs/reliable-storage.md)
- [只读 HTTP 接口说明](docs/http-api.md)
- [IIO 温度采集与板端验证](docs/iio-temperature.md)
- [原生构建、部署包和 systemd 验收](docs/board-deployment.md)
- [本机软件故障矩阵](docs/fault-matrix.md)
- [本机性能与长稳测试方法](docs/software-validation.md)
- [本机故障、性能与长稳结果](docs/software-validation-results.md)
- [温度记录协议 v1](docs/protocol.md)
- [串口输入链路与 PTY 验证边界](docs/serial-input.md)

本地 `experiments/` 保存文件 I/O、短读和 fd 所有权练习。它属于个人实验目录，正式网关使用 `include/utils/UniqueFd.h` 中的实现。
