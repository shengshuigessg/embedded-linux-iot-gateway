# 软件实现进度

盘点日期为 2026-11-30。任务编号沿用项目阶段清单。本页按可运行行为判断进度，区分代码已经写入、已经本地验证和仍需到目标环境验证的内容。

## 当前可运行链路

```text
PTY / 串口 → termios / poll → LineFramer → RecordParser ┐
IIO 温度属性 → 独立采集线程 → 换算并校验               ├→ 有界队列 → SQLite 写线程
                                                       └→ 采集状态 → 只读 HTTP
SQLite 写线程 → 已提交快照 → 只读 HTTP

启动 → 配置校验 → 日志初始化 → SQLite 打开与建表 → 进入事件循环
```

| 阶段 | 状态 | 能展示的能力或缺失环节 |
| --- | --- | --- |
| 01 工程基础 | 已实现 | CMake 构建、配置读取、日志、SQLite 打开及 `sensor_data` 建表、命令行入口 |
| 02 fd 与资源管理 | 已应用到网关 | `UniqueFd` 管理串口、信号和 PTY 主端，接管新描述符时关闭上一份资源 |
| 03 协议解析 | 已实现 | v1 JSON 行协议、LF／CRLF、512 字节上限、字段校验、坏帧跳过与超长帧恢复 |
| 04 串口输入 | 已实现 PTY 路径 | 非阻塞 raw 8N1、事件等待、挂断退出、SIGINT／SIGTERM 退出；实物 UART 参数与拔插行为待验证 |
| 05 工程验证 | 本地验收入口已具备 | CTest、PTY 自动测试、串口验证脚本、Sanitizer 构建选项和 GitHub Actions 配置；远程运行证据需在推送后记录 |
| 阶段二 可靠采集与存储 | 本地软件闭环已实现 | 采样入库、有界队列、单写线程、退避重连、限时排空及故障计数已接入；磁盘和日志大小在退出时报告 |
| 阶段三 软件接入与展示 | HTTP 和 IIO 软件链路通过本地验证 | `/health`、`/samples/latest`、模拟 sysfs 的 IIO 读取和存储；ARM、设备树和真实 I²C 仍待硬件验收 |
| 阶段四至五 | 尚未完成 | 故障矩阵、性能报告、systemd 部署和 Release 按原计划验收 |

## 本地测试覆盖

- 2026-11-30 在 Debian 13 / WSL2 用 GCC 14.2 从空目录构建，普通 Debug 构建与 ASan／UBSan 构建的 CTest 均为 **6/6 通过**。独立串口验证脚本的 PTY 和退出用例也通过。
- 阶段三在本机 WSL 的 Debug 与 ASan／UBSan 构建均通过 10/10 项 CTest。HTTP 和 IIO 用例分别连续通过三轮。x86_64 WSL 未暴露 IIO 设备目录，IIO 集成测试使用模拟 sysfs。
- 阶段二 CTest 共 8 项，新增 `gateway_storage` 和 `gateway_reconnect`。分别验证慢存储与锁失败、断开后换设备、半帧隔离和重连等待时退出。
- 阶段二在同一环境中完成 Debug 和 ASan／UBSan 两组构建，CTest 均为 8/8。存储、重连用例分别连续通过四轮。TSan 编译成功，但运行时在应用启动前报 `unexpected memory mapping`，此次没有得到数据竞争检测结果。
- PTY 测试等待网关报告就绪，再发送拆分写入、多帧、坏 JSON、超长内容和未结束的帧。测试核对输出记录、挂断日志与退出码。
- 信号测试覆盖串口空闲时的 SIGINT 与 SIGTERM，以及禁用串口时的 SIGTERM。
- `bash scripts/verify_serial.sh` 单独运行 PTY 和信号用例，失败返回非零。
- PTY 验证软件可见的 TTY 行为。真实电平、波特率误差、USB 驱动与设备重插需要实机证据。

## 下一阶段的最小验收

1. 使用目标板验证真实 UART、I²C／IIO 和 ARM 运行，核对设备型号、驱动和单位。
2. 执行阶段四的故障矩阵，记录吞吐、拒绝、资源和退出行为，再进行部署验证。
3. 软件接口与硬件复验见 [HTTP 接口说明](http-api.md)和 [IIO 采集说明](iio-temperature.md)。
