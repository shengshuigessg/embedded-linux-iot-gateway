"""Install into a temporary root and run the packaged gateway entry point."""

import argparse
import configparser
import json
import shlex
import signal
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
from test_gateway import eventually, gateway_process, http_port, request, require


def install_and_run(cmake, build, configuration, work):
    package = work / "package"
    target = work / "target"
    target.mkdir()
    subprocess.run([cmake, "--install", build, "--prefix", package, "--config", configuration],
                   check=True, timeout=15)
    installer = package / "share/embedded-linux-iot-gateway/deploy/install-systemd.sh"
    command = ["bash", installer, package, "--stage", target]
    subprocess.run(command, check=True, timeout=5)

    unit = configparser.ConfigParser(interpolation=None)
    unit.read(target / "etc/systemd/system/iot-gateway.service", encoding="utf-8")
    executable, flag, config_file = shlex.split(unit["Service"]["ExecStart"])
    require(flag == "--config", flag)
    binary = target / executable.lstrip("/")
    config_path = target / config_file.lstrip("/")
    document = json.loads(config_path.read_text(encoding="utf-8"))
    require(document["database"]["path"].startswith(f"/var/lib/{unit['Service']['StateDirectory']}/"),
            document["database"])
    require(document["logging"]["path"].startswith(f"/var/log/{unit['Service']['LogsDirectory']}/"),
            document["logging"])
    require(document["http"]["host"] == "127.0.0.1" and document["http"]["enabled"], document["http"])

    document["gateway"]["name"] = "keep-my-board-config"
    saved = json.dumps(document).encode("utf-8")
    config_path.write_bytes(saved)
    subprocess.run(command, check=True, timeout=5)
    require(config_path.read_bytes() == saved, "installer replaced existing configuration")

    fixture = work / "mock-iio/iio:device0"
    fixture.mkdir(parents=True)
    (fixture / "name").write_text("deployment-fixture\n", encoding="ascii")
    (fixture / "in_temp_input").write_text("23750\n", encoding="ascii")
    database = target / document["database"]["path"].lstrip("/")
    document["database"]["path"] = str(database)
    document["logging"]["path"] = str(target / document["logging"]["path"].lstrip("/"))
    document["http"]["port"] = 0
    document["iio"].update(enabled=True, root=str(fixture.parent), device_name="deployment-fixture", interval_ms=100)
    config_path.write_text(json.dumps(document), encoding="utf-8")

    with gateway_process(binary, config_path) as gateway:
        port = http_port(gateway)
        _, sample = eventually(lambda: request(port, "/samples/latest"), lambda result: result[0] == 200)
        require(sample["source_id"] == "iio_temp" and sample["temperature_c"] == 23.75, sample)
        require(request(port, "/health")[0] == 200, "installed service is not healthy")
        gateway.process.send_signal(signal.SIGTERM)
        gateway.finish()

    with sqlite3.connect(database) as db:
        saved_count = db.execute("SELECT count(*) FROM sensor_samples WHERE temperature_c = 23.75").fetchone()[0]
        require(saved_count > 0, "no committed sample in deployment state directory")

    document["iio"]["enabled"] = False
    config_path.write_text(json.dumps(document), encoding="utf-8")
    with gateway_process(binary, config_path) as gateway:
        port = http_port(gateway)
        status, sample = request(port, "/samples/latest")
        require(status == 200 and sample["temperature_c"] == 23.75, sample)
        gateway.process.send_signal(signal.SIGTERM)
        gateway.finish()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cmake")
    parser.add_argument("build", type=Path)
    parser.add_argument("configuration")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="gateway-deployment-") as directory:
        install_and_run(args.cmake, args.build, args.configuration, Path(directory))
    print("gateway deployment: PASS")
