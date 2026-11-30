"""Isolated software fault injection for the Linux gateway."""

import argparse
import json
import os
import resource
import shlex
import signal
import sqlite3
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.dont_write_bytecode = True
from test_gateway import (eventually, frame, gateway_process, http_port, record_line,
                          request, require, storage_counts, terminal)


def saved_sequences(path):
    with sqlite3.connect(path) as database:
        require(database.execute("PRAGMA quick_check").fetchone() == ("ok",), "SQLite quick_check failed")
        return [row[0] for row in database.execute("SELECT seq FROM sensor_samples ORDER BY id")]


def fragmented(binary, config):
    with terminal() as (master, slave):
        path = os.ttyname(slave)
        with gateway_process(binary, config, "--serial", path) as gateway:
            gateway.wait_for(f"serial opened and configured: {path}")
            for byte in frame(1):
                os.write(master, bytes((byte,)))
                time.sleep(0.001)
            os.write(master, frame(2) + frame(3) + frame(4)[:-1])
            gateway.wait_for(record_line(3))
            gateway.process.send_signal(signal.SIGTERM)
            gateway.finish()
            require(gateway.records() == [record_line(i) for i in (1, 2, 3)], gateway.log())
    require(saved_sequences(config.parent / "data/gateway.db") == [1, 2, 3], "unexpected persisted frames")


def capacity(binary, config):
    path = config.parent / "data/gateway.db"
    with gateway_process(binary, config, "--disable-serial") as gateway:
        gateway.wait_for("gateway running; press Ctrl+C to stop")
        gateway.process.send_signal(signal.SIGTERM)
        gateway.finish()
    with sqlite3.connect(path) as database:
        database.executescript("""
            INSERT INTO sensor_samples (source_id, seq, temperature_c, received_at_ms)
                VALUES ('seed', 1, 25, 1);
            CREATE TABLE fault_fixture (padding BLOB);
            CREATE TRIGGER force_file_growth AFTER INSERT ON sensor_samples WHEN NEW.seq = 2
                BEGIN INSERT INTO fault_fixture VALUES (zeroblob(65536)); END;
        """)

    # Keep the limit on this one subprocess. Ignore SIGXFSZ so SQLite observes the failed write.
    wrapper = config.with_name("ignore-file-limit-signal.sh")
    wrapper.write_text(f"#!/bin/sh\ntrap '' XFSZ\nexec {shlex.quote(str(binary))} \"$@\"\n", encoding="utf-8")
    wrapper.chmod(0o700)
    with terminal() as (master, slave):
        device = os.ttyname(slave)
        with gateway_process(wrapper, config, "--serial", device) as gateway:
            gateway.wait_for(f"serial opened and configured: {device}")
            limit = path.stat().st_size
            resource.prlimit(gateway.process.pid, resource.RLIMIT_FSIZE, (limit, limit))
            os.write(master, frame(2))
            gateway.finish(expected=1)
            counts = storage_counts(gateway)
            require(counts["accepted"] == counts["failed"] == 1 and counts["committed"] == 0, counts)
            require("sample write failed:" in gateway.log(), gateway.log())
    require(saved_sequences(path) == [1], "failed write changed earlier committed rows")
    with sqlite3.connect(path) as database:
        require(database.execute("SELECT count(*) FROM fault_fixture").fetchone() == (0,), "partial transaction")


def streaming_shutdown(binary, config):
    with terminal() as (master, slave):
        device = os.ttyname(slave)
        with gateway_process(binary, config, "--serial", device) as gateway:
            gateway.wait_for(f"serial opened and configured: {device}")
            stop = threading.Event()
            errors = []

            def produce():
                sequence = 1
                os.set_blocking(master, False)
                pending = b""
                try:
                    while not stop.is_set():
                        if not pending:
                            pending = frame(sequence)
                            sequence += 1
                        try:
                            pending = pending[os.write(master, pending):]
                        except BlockingIOError:
                            pass
                        stop.wait(0.004)
                except OSError as error:
                    errors.append(error)

            producer = threading.Thread(target=produce, daemon=True)
            producer.start()
            try:
                gateway.wait_for(record_line(20))
                gateway.process.send_signal(signal.SIGTERM)
                gateway.finish()
            finally:
                stop.set()
                producer.join(timeout=2)
            require(not producer.is_alive() and not errors, errors)
            require("shutdown signal received: 15" in gateway.log(), gateway.log())
            counts = storage_counts(gateway)
            require(counts["accepted"] >= 20 and counts["accepted"] == counts["committed"], counts)
            require(counts["failed"] == counts["abandoned"] == 0, counts)
    rows = saved_sequences(config.parent / "data/gateway.db")
    require(len(rows) == counts["committed"] and rows == sorted(set(rows)), rows)


def crash_restart(binary, config):
    document = json.loads(config.read_text(encoding="utf-8"))
    document["http"].update(enabled=True, host="127.0.0.1", port=0)
    config.write_text(json.dumps(document), encoding="utf-8")
    path = config.parent / "data/gateway.db"
    with terminal() as (master, slave):
        device = os.ttyname(slave)
        with gateway_process(binary, config, "--serial", device) as gateway:
            port = http_port(gateway)
            gateway.wait_for(f"serial opened and configured: {device}")
            os.write(master, frame(1))
            eventually(lambda: request(port, "/samples/latest"), lambda value: value[1].get("seq") == 1)
            with sqlite3.connect(path) as blocker:
                blocker.execute("BEGIN IMMEDIATE")
                os.write(master, frame(2))
                gateway.wait_for(record_line(2))
                gateway.process.kill()
                gateway.finish(expected=-signal.SIGKILL)

        with gateway_process(binary, config, "--serial", device) as gateway:
            port = http_port(gateway)
            gateway.wait_for(f"serial opened and configured: {device}")
            require(request(port, "/samples/latest")[1].get("seq") == 1, "restart returned an uncommitted sample")
            os.write(master, frame(3))
            eventually(lambda: request(port, "/samples/latest"), lambda value: value[1].get("seq") == 3)
            gateway.process.send_signal(signal.SIGTERM)
            gateway.finish()
    require(saved_sequences(path) == [1, 3], "incorrect persisted rows after SIGKILL and restart")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    cases = {case.__name__: case for case in (fragmented, capacity, streaming_shutdown, crash_restart)}
    parser.add_argument("scenario", choices=cases)
    parser.add_argument("binary", type=Path)
    parser.add_argument("config", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="gateway-fault-") as directory:
        config = Path(directory) / "gateway.json"
        config.write_bytes(args.config.read_bytes())
        cases[args.scenario](args.binary.resolve(), config)
    print(f"gateway fault {args.scenario}: PASS")
