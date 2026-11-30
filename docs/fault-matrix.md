# 本机软件故障矩阵

在 Linux 或 WSL 中执行，CTest 会给每个用例隔离临时目录、数据库和设备输入。需要 Python 3、SQLite 运行库、Linux PTY 和 `/proc`。容量故障使用 Linux 的进程文件大小限制，作用域仅为受测进程。

```sh
cmake -S . -B build-validation -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-validation --parallel
ctest --test-dir build-validation --output-on-failure
ctest --test-dir build-validation -L fault --repeat until-fail:3 --output-on-failure
```

| 场景 | 触发方式 | 验收依据 | 恢复或收尾 | CTest |
| --- | --- | --- | --- | --- |
| 分片、合帧和输入中断 | 实际 PTY 逐字节发送一条记录，再发送两条完整记录加未结束半帧 | 输出顺序与 SQLite 中序号均为 `1,2,3`，半帧未入库 | 持续连接中收到 SIGTERM 后正常退出 | `fault_fragmented`，`protocol_tests` |
| 坏帧、超长帧 | 合法帧前后插入坏 JSON 和超过上限的帧 | 后续合法帧仍入库，错误帧未保存 | 到下一分隔符恢复解析 | `gateway_pty`，`protocol_tests` |
| 断连与换设备 | 关闭 PTY 主端后更新设备符号链接 | 进入退避，换端点后继续采集，旧半帧未拼接，fd 数量未增加 | 恢复路径可读或在退避期间 SIGTERM | `gateway_reconnect` |
| 慢消费者和过载 | SQLite 外部写锁，容量 2，发送 80 条 | 峰值为 2，接收加拒绝等于输入数，已接收记录均提交 | 释放锁并退出，数据计数守恒 | `gateway_storage` |
| SQLite 锁超时 | 外部持锁超过网关的 busy timeout | 确认写失败和退出码 1，失败记录未提交，历史数据可读 | 释放锁后完成关闭检查 | `gateway_storage` |
| 数据目录不可写或不可用 | 将待建数据库父目录替换为普通文件 | 启动失败有明确错误，退出码 1 | 修正配置或路径再启动 | `gateway_storage` |
| 受控容量不足 | 用临时 SQLite 触发器要求文件增长，对测试子进程设 `RLIMIT_FSIZE` 并忽略 `SIGXFSZ` | SQLite 写失败进入网关错误路径，退出码 1，失败事务无残留，旧记录保留，`quick_check` 为 `ok` | 结束进程即撤去限制，恢复临时库读出 | `fault_capacity` |
| IIO 设备缺失、坏读值、歧义 | 模拟 sysfs 缺设备、无效值、超范围与同名设备 | 降级状态和错误计数，失败阶段串口仍可入库 | 修复 fixture 后恢复读值 | `gateway_iio` |
| 空闲、持续输入与带积压退出 | 对空闲串口、禁用串口、持续输入及队列过载场景发 SIGINT 或 SIGTERM | 可退出，所有入队记录与提交、失败和放弃计数一致 | 停止生产和采集，排空后关闭数据库 | `gateway_shutdown`，`fault_streaming_shutdown`，`gateway_storage` |
| 进程异常终止和重启 | 先提交第 1 条，锁住下一次写入并在接收第 2 条后发 SIGKILL | 重启 HTTP 仍显示第 1 条，第 2 条未提交，新第 3 条可入库，`quick_check` 为 `ok` | 使用同一数据库重启 | `fault_crash_restart` |
| 服务入口失败与恢复 | 占用 HTTP 端口、测试慢客户端或临时安装后重启 | 启动冲突返回失败，慢请求超时，安装后重启保留已提交记录 | 释放端口或重启已安装程序 | `gateway_http`，`gateway_deployment` |

实际 USB 拔插、I²C 驱动和电气异常、ARM 板端服务权限、真实掉电属于实机验证。进程级文件限制与 SIGKILL 用例用于验证本地软件故障路径。
