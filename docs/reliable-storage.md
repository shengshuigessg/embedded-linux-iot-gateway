# 阶段二可靠采集与存储

主线程拥有信号 fd、串口 fd 和分帧器。它校验帧并把带接收时间的记录交给有界队列。写线程独占 SQLite 连接与预编译插入语句。队列锁保护队列与统计，执行 SQL 时不持有队列锁。写线程只在 SQLite 插入成功后推进已提交数和最新记录。

```text
serial/PTY -> framer -> validated record -> bounded queue -> SQLite writer
                   signalfd -> main loop <- eventfd on storage failure
```

`sensor_samples` 表记录 `source_id`、原设备 `seq`、`temperature_c` 与 `received_at_ms`。时间戳是网关接收时的 Unix 毫秒，可用于展示。退避和排空采用单调时钟。`id` 由数据库产生。设备重启后可从任意序号重新发送；当前按接收顺序追加，保留重号和重传。旧 `sensor_data` 表保留，不迁移数据。

每条插入使用 SQLite 隐式事务。连接请求 DELETE 日志模式和 FULL 同步，锁等待配置为 250 毫秒。失败时网关通过 `eventfd` 退出采集并报告异常。正常停止会关闭输入与队列，在 2 秒排空期限之后停止领取下一条样本。已经开始的同步写需要返回后才能 join。磁盘和文件系统卡住时没有硬实时退出保证。

队列满时拒绝新记录，现有队列仍按 FIFO 处理。退出时 `accepted = committed + failed + abandoned`，`accepted + rejected` 是提交给队列的有效样本。`peak` 是排队数量峰值，不含正在执行的 SQLite 写入。程序同时上报关闭时的数据库和日志大小。滚动保留尚未实现。

串口默认重连。失败后关闭旧 fd、丢弃半帧，按 100 毫秒起步、2 秒封顶等待。成功后退避复位。断开的硬件应通过可稳定解析的设备路径使用。PTY 测试通过切换符号链接模拟设备再次出现。真实器件的 USB 热插拔行为需实机验证。

`gateway_storage` 在独立临时数据库中模拟慢存储、锁超时和不可用路径。`gateway_reconnect` 验证设备缺失后可恢复、两次连接的半帧不会拼接、fd 数量不增加、等待重连时能够响应 SIGTERM。运行命令为 `ctest --test-dir build-linux --output-on-failure`。
