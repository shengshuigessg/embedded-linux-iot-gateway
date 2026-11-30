# IIO 温度采集

网关在独立线程读取 Linux IIO 的温度属性，生成与串口记录相同的 `Record`。它沿同一个队列和 SQLite 写线程提交，提交后即可通过 HTTP 查询。每次采样按 sysfs `name` 匹配设备，设备编号改变时仍能重新识别。同名多设备目前视为配置歧义。

可在 `config/gateway.json` 设置：

```json
"iio": {
  "enabled": true,
  "root": "/sys/bus/iio/devices",
  "device_name": "bme280",
  "source_id": "iio_temp",
  "interval_ms": 2000
}
```

`device_name` 必须与板上的 `name` 属性一致。`source_id` 应与串口设备的来源区分。采样间隔从读完属性后开始等待，允许范围为 50 至 3600000 毫秒。若同时开启 HTTP，将 `http.stale_after_ms` 设为大于实际采集和提交间隔。IIO 来源序号为网关在本次运行内生成的递增编号，重启会重新计数。

优先使用 `in_temp_input`，其单位为毫摄氏度。缺少该属性时读取 `in_temp_raw`、`in_temp_scale` 和可选 `in_temp_offset`，用 `(raw + offset) × scale / 1000` 得到摄氏温度，缺省偏移为零。已存在的 processed 属性读取失败时报告错误。空值、无效数字、零 scale、超范围值和同名设备歧义都会跳过该次采样。查询保留最后一条已提交记录，`/health` 会反映当前读错误。[Linux IIO 核心接口](https://docs.kernel.org/driver-api/iio/core.html) · [IIO sysfs ABI](https://www.kernel.org/doc/Documentation/ABI/testing/sysfs-bus-iio)

板端验证步骤：

1. 核对实际模块型号、主板电平和 I²C 总线，使用目标板已有的 Linux 驱动及对应设备树配置。
2. 记录系统架构、内核、设备树及驱动版本，检查 `dmesg` 或内核日志中的设备绑定情况。
3. 在 `/sys/bus/iio/devices/` 下读取 `iio:device*/name`，对选中的设备读取实际存在的 `in_temp_input` 或 raw、scale、offset 属性。
4. 启用网关的 IIO 输入与本地 HTTP，用 `GET /health` 和 `GET /samples/latest` 核对来源、温度单位和数据年龄。直接查询 SQLite 确认结果写入 `sensor_samples`。
5. 记录一次设备缺失或错误配置后的健康变化与恢复。改线前断电。

本机集成测试使用临时目录模拟 sysfs，覆盖读值和单位换算、无效值、设备缺失、同名歧义、恢复及停止。测试中的 PTY 与 IIO 同时运行，可检查传感器错误期间串口继续入库。真实 I²C、电气和板端内核驱动仍需实机验证。同步 sysfs 调用由读线程独立执行，退出会唤醒采样间隔的等待，已进入的实际内核读取仍需驱动返回。
