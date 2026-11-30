"""Linux integration tests for the gateway process and its PTY input."""

import argparse
import http.client
import json
import os
import pty
import re
import select
import signal
import socket
import sqlite3
import subprocess
import tempfile
import termios
import time
from contextlib import contextmanager
from pathlib import Path


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def frame(sequence):
    record = {"v": 1, "source_id": "probe", "seq": sequence, "temperature_c": 25}
    return json.dumps(record, separators=(",", ":")).encode("ascii") + b"\n"


def record_line(sequence):
    return f"record: source=probe seq={sequence} temperature_c=25"


@contextmanager
def terminal():
    master, slave = pty.openpty()
    try:
        yield master, slave
    finally:
        if master is not None:
            os.close(master)
        os.close(slave)


class Gateway:
    def __init__(self, binary, config, *options):
        self.process = subprocess.Popen(
            [binary, "--config", config, *options], cwd=config.parent,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0,
        )
        self.output = b""

    def wait_for(self, line, occurrences=1):
        marker = line.encode("utf-8") + b"\n"
        self.wait_until(lambda: self.output.count(marker) >= occurrences,
                        f"Missing {line!r} ({occurrences} expected)")

    def wait_until(self, predicate, message):
        deadline = time.monotonic() + 5
        while not predicate():
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([self.process.stdout], [], [], remaining)[0]:
                break
            chunk = os.read(self.process.stdout.fileno(), 4096)
            if not chunk:
                break
            self.output += chunk
        require(predicate(), f"{message}\n{self.log()}")

    def log(self):
        return self.output.decode("utf-8", errors="replace")

    def finish(self, expected=0):
        tail, _ = self.process.communicate(timeout=3)
        self.output += tail
        require(self.process.returncode == expected, f"Exit {self.process.returncode}\n{self.log()}")

    def records(self):
        return [line for line in self.log().splitlines() if line.startswith("record:")]


@contextmanager
def gateway_process(binary, config, *options):
    gateway = Gateway(binary, config, *options)
    try:
        yield gateway
    finally:
        if gateway.process.poll() is None:
            gateway.process.kill()
        gateway.process.communicate(timeout=3)


def test_cli(binary, config):
    for bad in ("115200junk", "-1", "99999999999999999"):
        result = subprocess.run([binary, "--baud", bad, "--help"], capture_output=True, timeout=3)
        require(result.returncode == 2 and b"invalid baud rate" in result.stderr, result)
    good = subprocess.run([binary, "--baud", "115200", "--help"], capture_output=True, timeout=3)
    require(good.returncode == 0 and b"Usage:" in good.stdout, good)

    document = json.loads(config.read_text(encoding="utf-8"))
    invalid = config.with_name("invalid.json")
    for value in (115200.5, 4295082496):
        document["serial"]["baudrate"] = value
        invalid.write_text(json.dumps(document), encoding="utf-8")
        result = subprocess.run([binary, "--config", invalid], capture_output=True, timeout=3)
        require(result.returncode == 1 and b"serial.baudrate must be an integer" in result.stderr, result)


def test_pty(binary, config):
    master, slave = pty.openpty()
    try:
        path = os.ttyname(slave)
        attrs = termios.tcgetattr(slave)
        attrs[0] |= termios.IXOFF | termios.IXANY
        attrs[2] |= termios.CSTOPB
        termios.tcsetattr(slave, termios.TCSANOW, attrs)
        with gateway_process(binary, config, "--serial", path, "--exit-on-disconnect") as gateway:
            gateway.wait_for(f"serial opened and configured: {path}")
            attrs = termios.tcgetattr(slave)
            require(not attrs[0] & (termios.IXON | termios.IXOFF | termios.IXANY), "Software flow control remains enabled")
            require(not attrs[2] & termios.CSTOPB, "Expected one stop bit")

            first = frame(1)
            os.write(master, first[:8])
            os.write(master, first[8:] + frame(2))
            gateway.wait_for(record_line(2))
            os.write(master, b"{\n" + b"x" * 600 + b"\n" + frame(3) + frame(4)[:-1])
            gateway.wait_for(record_line(3))
            os.close(master)
            master = None
            gateway.finish()
            require(gateway.records() == [record_line(i) for i in (1, 2, 3)], gateway.log())
            require("frame rejected: invalid JSON" in gateway.log(), gateway.log())
            require("serial input disconnected" in gateway.log(), gateway.log())
        with sqlite3.connect(config.parent / "data/gateway.db") as database:
            rows = database.execute(
                "SELECT source_id, seq, temperature_c, received_at_ms FROM sensor_samples ORDER BY id"
            ).fetchall()
        require([row[:3] for row in rows] == [("probe", i, 25.0) for i in (1, 2, 3)], rows)
        require(all(row[3] > 0 for row in rows), rows)
    finally:
        if master is not None:
            os.close(master)
        os.close(slave)


def test_shutdown(binary, config):
    with terminal() as (_, slave):
        path = os.ttyname(slave)
        for sig in (signal.SIGINT, signal.SIGTERM):
            with gateway_process(binary, config, "--serial", path) as gateway:
                gateway.wait_for(f"serial opened and configured: {path}")
                gateway.process.send_signal(sig)
                gateway.finish()
                require(f"shutdown signal received: {sig.value}" in gateway.log(), gateway.log())
                require(not gateway.records(), gateway.log())

    with gateway_process(binary, config, "--serial", "/missing-serial-device", "--disable-serial") as gateway:
        gateway.wait_for("gateway running; press Ctrl+C to stop")
        gateway.process.send_signal(signal.SIGTERM)
        gateway.finish()
        require("shutdown signal received: 15" in gateway.log(), gateway.log())
        require("database closed" in gateway.log(), gateway.log())


def storage_counts(gateway):
    match = re.search(r"storage summary: (.*)", gateway.log())
    require(match is not None, gateway.log())
    return {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", match[1])}


def test_storage(binary, config):
    document = json.loads(config.read_text(encoding="utf-8"))
    document["storage"] = {"queue_capacity": 2}
    config.write_text(json.dumps(document), encoding="utf-8")
    path = config.parent / "data/gateway.db"

    with terminal() as (master, slave):
        device = os.ttyname(slave)
        with gateway_process(binary, config, "--serial", device) as gateway:
            gateway.wait_for(f"serial opened and configured: {device}")
            with sqlite3.connect(path) as blocker:
                blocker.execute("BEGIN IMMEDIATE")
                payload = b"".join(frame(i) for i in range(1, 81))
                offset = 0
                while offset < len(payload):
                    offset += os.write(master, payload[offset:])
                gateway.wait_for(record_line(80))
            gateway.process.send_signal(signal.SIGTERM)
            gateway.finish()
            counts = storage_counts(gateway)
            require(counts["rejected"] > 0 and counts["peak"] == 2, counts)
            require(counts["accepted"] + counts["rejected"] == 80, counts)
            require(counts["accepted"] == counts["committed"], counts)
            require(counts["failed"] == counts["abandoned"] == 0, counts)
            require(re.search(r"database_bytes=[1-9]\d* log_bytes=[1-9]\d*", gateway.log()), gateway.log())
            with sqlite3.connect(path) as database:
                before = database.execute("SELECT count(*) FROM sensor_samples").fetchone()[0]
            require(before == counts["committed"], counts)

    with terminal() as (master, slave):
        device = os.ttyname(slave)
        with gateway_process(binary, config, "--serial", device) as gateway:
            gateway.wait_for(f"serial opened and configured: {device}")
            with sqlite3.connect(path) as blocker:
                blocker.execute("BEGIN IMMEDIATE")
                os.write(master, frame(81))
                gateway.finish(expected=1)
            counts = storage_counts(gateway)
            require(counts["accepted"] == counts["failed"] == 1 and counts["committed"] == 0, counts)
            require("sample write failed: database is locked" in gateway.log(), gateway.log())
            with sqlite3.connect(path) as database:
                after = database.execute("SELECT count(*) FROM sensor_samples").fetchone()[0]
            require(after == before, (before, after))

    document["database"]["path"] = "blocked/gateway.db"
    config.write_text(json.dumps(document), encoding="utf-8")
    (config.parent / "blocked").touch()
    with gateway_process(binary, config, "--disable-serial") as gateway:
        gateway.finish(expected=1)
        require("database open failed" in gateway.log(), gateway.log())


def test_reconnect(binary, config):
    link = config.parent / "serial-device"
    with gateway_process(binary, config, "--serial", link) as gateway:
        gateway.wait_for("; retry in 100 ms")
        with terminal() as (master, slave):
            first_device = os.ttyname(slave)
            link.symlink_to(first_device)
            gateway.wait_for(f"serial opened and configured: {link}")
            fds = Path(f"/proc/{gateway.process.pid}/fd")
            connected_fds = len(list(fds.iterdir()))
            os.write(master, frame(1) + frame(99)[:10])
            gateway.wait_for(record_line(1))
            link.unlink()
        gateway.wait_for("serial input disconnected; retry in 100 ms")

        with terminal() as (master, slave):
            link.symlink_to(os.ttyname(slave))
            gateway.wait_for(f"serial opened and configured: {link}", occurrences=2)
            require(len(list(fds.iterdir())) <= connected_fds, "file descriptor count grew after reconnect")
            os.write(master, frame(99)[10:] + frame(2))
            gateway.wait_for(record_line(2))
            previous = gateway.output.count(b"; retry in 200 ms\n")
            link.unlink()
        gateway.wait_for("; retry in 200 ms", occurrences=previous + 1)
        gateway.process.send_signal(signal.SIGTERM)
        gateway.finish()
        require(gateway.records() == [record_line(1), record_line(2)], gateway.log())
        counts = storage_counts(gateway)
        require(counts["committed"] == 2, counts)


def http_port(gateway):
    pattern = rb"HTTP listening on 127\.0\.0\.1:(\d+)\n"
    gateway.wait_until(lambda: re.search(pattern, gateway.output), "Missing HTTP listener")
    return int(re.search(pattern, gateway.output)[1])


def request(port, path, method="GET"):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    try:
        connection.request(method, path)
        response = connection.getresponse()
        require(response.getheader("Connection") == "close", response.headers)
        return response.status, json.loads(response.read())
    finally:
        connection.close()


def eventually(action, predicate):
    deadline = time.monotonic() + 5
    while True:
        result = action()
        if predicate(result):
            return result
        require(time.monotonic() < deadline, result)
        time.sleep(0.025)


def test_http(binary, config):
    document = json.loads(config.read_text(encoding="utf-8"))
    document["http"] = {"enabled": True, "host": "127.0.0.1", "port": 0, "stale_after_ms": 1500}
    config.write_text(json.dumps(document), encoding="utf-8")

    with terminal() as (master, slave):
        device = os.ttyname(slave)
        with gateway_process(binary, config, "--serial", device) as gateway:
            port = http_port(gateway)
            gateway.wait_for(f"serial opened and configured: {device}")
            status, health = request(port, "/health")
            require(status == 503 and health["serial"] == "connected" and health["storage_healthy"], health)
            require(health["sample_age_ms"] is None and health["queue_depth"] == 0, health)
            require(request(port, "/samples/latest") == (404, {"error": "no_samples"}), "expected empty database")
            require(request(port, "/missing")[0] == 404, "expected unknown route")
            require(request(port, "/health", "POST")[0] == 405, "expected read-only route")

            os.write(master, frame(1))
            _, latest = eventually(lambda: request(port, "/samples/latest"), lambda value: value[0] == 200)
            require(latest["seq"] == 1 and latest["temperature_c"] == 25.0 and not latest["stale"], latest)
            require(request(port, "/health")[0] == 200, "expected healthy after commit")

            with sqlite3.connect(config.parent / "data/gateway.db") as blocker:
                blocker.execute("BEGIN IMMEDIATE")
                os.write(master, frame(2))
                gateway.wait_for(record_line(2))
                _, snapshot = request(port, "/samples/latest")
                require(snapshot["seq"] == 1, snapshot)
            eventually(lambda: request(port, "/samples/latest"), lambda value: value[1].get("seq") == 2)

            for payload, code in ((b"GET /health HTTP/1.1\r\n\r\n", 400),
                                  (b"GET /health HTTP/1.1\r\nHost: localhost\r\nX: " + b"x" * 8160, 431),
                                  (b"GET /health HTTP/1.1\r\n", 408)):
                with socket.create_connection(("127.0.0.1", port), timeout=3) as client:
                    client.sendall(payload)
                    with client.makefile("rb") as response:
                        require(response.readline().startswith(f"HTTP/1.1 {code} ".encode()), code)

            _, stale = eventually(lambda: request(port, "/samples/latest"), lambda value: value[1].get("stale"))
            require(stale["seq"] == 2 and request(port, "/health")[0] == 503, stale)
            with socket.create_connection(("127.0.0.1", port), timeout=3) as slow_client:
                slow_client.sendall(b"GET /health HTTP/1.1\r\n")
                gateway.process.send_signal(signal.SIGTERM)
                gateway.finish()

    with gateway_process(binary, config, "--disable-serial") as gateway:
        port = http_port(gateway)
        status, latest = request(port, "/samples/latest")
        require(status == 200 and latest["seq"] == 2, latest)
        status, health = request(port, "/health")
        require(status == 200 and health["serial"] == "disabled" and health["committed"] == 0, health)
        gateway.process.send_signal(signal.SIGTERM)
        gateway.finish()

    with socket.socket() as occupied:
        occupied.bind(("127.0.0.1", 0))
        occupied.listen()
        document["http"]["port"] = occupied.getsockname()[1]
        config.write_text(json.dumps(document), encoding="utf-8")
        with gateway_process(binary, config, "--disable-serial") as gateway:
            gateway.finish(expected=1)
            require("HTTP startup failed" in gateway.log(), gateway.log())


def test_iio(binary, config):
    document = json.loads(config.read_text(encoding="utf-8"))
    document["http"] = {"enabled": True, "host": "127.0.0.1", "port": 0}
    document["iio"] = {"enabled": True, "root": "mock-iio", "device_name": "mock-temperature",
                       "source_id": "iio_probe", "interval_ms": 100}
    config.write_text(json.dumps(document), encoding="utf-8")
    device = config.parent / "mock-iio/iio:device7"
    processed = device / "in_temp_input"

    def put(path, text):
        pending = path.with_suffix(".tmp")
        pending.write_text(text + "\n", encoding="ascii")
        pending.replace(path)

    def sensor_health(port, state):
        return eventually(lambda: request(port, "/health"), lambda value: value[1].get("iio") == state)

    def latest_is(port, source, temperature):
        return eventually(lambda: request(port, "/samples/latest"),
                          lambda value: value[0] == 200 and value[1]["source_id"] == source
                          and value[1]["temperature_c"] == temperature)

    with terminal() as (master, slave):
        path = os.ttyname(slave)
        with gateway_process(binary, config, "--serial", path) as gateway:
            port = http_port(gateway)
            gateway.wait_for(f"serial opened and configured: {path}")
            status, health = sensor_health(port, "error")
            require(status == 503 and health["iio_read_errors"] > 0, health)
            require(request(port, "/samples/latest")[0] == 404, "missing sensor produced a record")

            device.mkdir(parents=True)
            put(processed, "21500")
            put(device / "name", "mock-temperature")
            latest_is(port, "iio_probe", 21.5)
            status, health = sensor_health(port, "ready")
            require(status == 200 and health["iio_sample_age_ms"] is not None, health)

            put(processed, "not-a-number")
            status, health = sensor_health(port, "error")
            require(status == 503, health)
            _, last_good = request(port, "/samples/latest")
            require(last_good["source_id"] == "iio_probe" and last_good["temperature_c"] == 21.5, last_good)
            os.write(master, frame(70))
            latest_is(port, "probe", 25)
            require(request(port, "/health")[0] == 503, "serial data must not hide an IIO failure")

            put(device / "in_temp_raw", "1000")
            put(device / "in_temp_scale", "20")
            put(device / "in_temp_offset", "250")
            processed.unlink()
            latest_is(port, "iio_probe", 25.0)
            require(sensor_health(port, "ready")[0] == 200, "raw sensor did not recover")
            latest_count = request(port, "/health")[1]["iio_read_errors"]

            put(device / "in_temp_raw", "100000")
            status, health = sensor_health(port, "error")
            require(status == 503 and health["iio_read_errors"] > latest_count, health)
            put(device / "in_temp_raw", "1000")
            require(sensor_health(port, "ready")[0] == 200, "out-of-range recovery failed")

            duplicate = device.with_name("iio:device8")
            duplicate.mkdir()
            put(duplicate / "name", "mock-temperature")
            require(sensor_health(port, "error")[0] == 503, "ambiguous sensor must be rejected")
            gateway.process.send_signal(signal.SIGTERM)
            gateway.finish()

    with sqlite3.connect(config.parent / "data/gateway.db") as database:
        values = database.execute("SELECT DISTINCT temperature_c FROM sensor_samples WHERE source_id = ?",
                                  ("iio_probe",)).fetchall()
        require({row[0] for row in values} == {21.5, 25.0}, values)

    (duplicate / "name").unlink()
    document["iio"]["interval_ms"] = 60000
    config.write_text(json.dumps(document), encoding="utf-8")
    with gateway_process(binary, config, "--disable-serial") as gateway:
        port = http_port(gateway)
        require(sensor_health(port, "ready")[0] == 200, "IIO alone should report healthy")
        gateway.process.send_signal(signal.SIGTERM)
        gateway.finish()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    tests = {"cli": test_cli, "pty": test_pty, "shutdown": test_shutdown,
             "storage": test_storage, "reconnect": test_reconnect, "http": test_http, "iio": test_iio}
    parser.add_argument("scenario", choices=tests)
    parser.add_argument("binary", type=Path)
    parser.add_argument("config", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="gateway-tests-") as directory:
        config = Path(directory) / "gateway.json"
        config.write_bytes(args.config.read_bytes())
        tests[args.scenario](args.binary.resolve(), config)
    print(f"gateway {args.scenario}: PASS")
