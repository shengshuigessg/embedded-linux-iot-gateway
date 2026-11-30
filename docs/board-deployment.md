# Linux 网关部署

优先在目标板原生构建，产物使用目标系统的 CPU 架构和运行库。部署需要使用 systemd 的 Linux 系统，下面的依赖命令适用于 Debian 或 Ubuntu。其他发行版安装相应的 C++17 工具链、CMake、SQLite3 开发包、nlohmann JSON 头文件和 Python 3。`curl` 用于板端验收 HTTP。

```sh
sudo apt-get update
sudo apt-get install -y g++ cmake libsqlite3-dev nlohmann-json3-dev python3 curl
cmake -S . -B build-board -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-board --parallel 2
ctest --test-dir build-board --output-on-failure
cpack --config build-board/CPackConfig.cmake -G TGZ -B build-board/packages
```

包名标注构建目标架构，并生成 `.sha256` 文件。校验后解压，进入解压目录。二进制仍依赖构建系统对应的 C++ 和 SQLite 运行库，跨机使用前应核对 `uname -m`、`readelf -h bin/iot_gateway`、`ldd bin/iot_gateway` 和 `bin/iot_gateway --help`。 [CMake 安装规则](https://cmake.org/cmake/help/latest/command/install.html)

## 预览安装布局

在解压目录执行以下命令可生成临时安装树：

```sh
STAGE=$(mktemp -d)
bash share/embedded-linux-iot-gateway/deploy/install-systemd.sh "$PWD" --stage "$STAGE"
find "$STAGE" -type f -print
```

安装布局如下：

| 文件或目录 | 作用 |
| --- | --- |
| `/usr/local/bin/iot_gateway` | 网关二进制 |
| `/etc/embedded-linux-iot-gateway/gateway.json` | 板端配置，重复安装时保存原内容 |
| `/etc/systemd/system/iot-gateway.service` | systemd 服务单元 |
| `/var/lib/embedded-linux-iot-gateway/` | SQLite 数据，由 systemd 建立 |
| `/var/log/embedded-linux-iot-gateway/` | 网关日志，由 systemd 建立 |

服务使用动态非特权用户。systemd 负责托管可写的状态和日志目录，并将其他系统路径设为只读。IIO sysfs 需要目标设备属性可读。若启用物理串口，应先核对设备的属组，再由管理员按实际属组设置该服务的 `SupplementaryGroups=`，例如 Debian 上的 `dialout`。 [systemd 执行环境](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html)

## 在目标板启用

首次安装前检查 `/usr/local/bin/iot_gateway` 和 `iot-gateway.service` 是否已被其他软件使用。更新时先备份原二进制、单元和配置，再停止本服务。安装脚本在服务运行时会拒绝覆盖，既有配置和数据库保留。

```sh
sudo bash share/embedded-linux-iot-gateway/deploy/install-systemd.sh "$PWD" --apply
sudo systemd-analyze verify /etc/systemd/system/iot-gateway.service
sudo systemctl start iot-gateway.service
systemctl is-active iot-gateway.service
curl -i http://127.0.0.1:8080/health
curl -i http://127.0.0.1:8080/samples/latest
sudo journalctl -u iot-gateway.service -n 40 --no-pager
```

部署模板已启用 HTTP，监听 `127.0.0.1:8080`。首次空库时健康接口应可访问，最新值返回 `404 no_samples`。串口和 IIO 待实际设备配置后开启。按 [IIO 温度采集](iio-temperature.md) 核对 `name` 和读值，编辑 `/etc/embedded-linux-iot-gateway/gateway.json`、重启服务，再核对最新温度、错误计数和 SQLite。若需要从开发机查询本地接口，使用 SSH 端口转发，监听地址保持回环。

验收通过后可用 `sudo systemctl enable iot-gateway.service` 设置开机启动。验证 `restart` 后仍可读到已提交采样，验证 `stop` 后端口关闭。更新出现问题时先停止服务，恢复备份的程序、单元文件及需要回退的配置，然后执行 `sudo systemctl daemon-reload` 与 `sudo systemctl start iot-gateway.service`。持久数据留在原目录。 [systemd-analyze verify 说明](https://www.freedesktop.org/software/systemd/man/latest/systemd-analyze.html)
