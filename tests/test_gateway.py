"""Linux integration tests for the gateway process and its PTY input."""

import argparse
import json
import os
import pty
import select
import signal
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

    def wait_for(self, line):
        marker = line.encode("utf-8") + b"\n"
        deadline = time.monotonic() + 5
        while marker not in self.output:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([self.process.stdout], [], [], remaining)[0]:
                break
            chunk = os.read(self.process.stdout.fileno(), 4096)
            if not chunk:
                break
            self.output += chunk
        require(marker in self.output, f"Missing {line!r}\n{self.log()}")

    def log(self):
        return self.output.decode("utf-8", errors="replace")

    def finish(self):
        tail, _ = self.process.communicate(timeout=3)
        self.output += tail
        require(self.process.returncode == 0, f"Exit {self.process.returncode}\n{self.log()}")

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
        with gateway_process(binary, config, "--serial", path) as gateway:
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


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    tests = {"cli": test_cli, "pty": test_pty, "shutdown": test_shutdown}
    parser.add_argument("scenario", choices=tests)
    parser.add_argument("binary", type=Path)
    parser.add_argument("config", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="gateway-tests-") as directory:
        config = Path(directory) / "gateway.json"
        config.write_bytes(args.config.read_bytes())
        tests[args.scenario](args.binary.resolve(), config)
    print(f"gateway {args.scenario}: PASS")
