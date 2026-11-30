#!/usr/bin/env python3
"""Replay paced PTY input and record gateway behavior using only Python's standard library."""

import argparse
import hashlib
import http.client
import json
import math
import os
import platform
import pty
import re
import select
import signal
import sqlite3
import subprocess
import tempfile
import time
from pathlib import Path


def require(condition, message):
    if not condition:
        raise RuntimeError(str(message))


def frame(sequence):
    return (f'{{"v":1,"source_id":"bench","seq":{sequence},"temperature_c":25.0}}\n').encode("ascii")


def send(fd, payload):
    deadline = time.monotonic() + 3
    remaining = memoryview(payload)
    while remaining:
        try:
            count = os.write(fd, remaining)
            require(count > 0, "PTY write made no progress")
            remaining = remaining[count:]
        except BlockingIOError:
            timeout = max(0, deadline - time.monotonic())
            require(select.select([], [fd], [], timeout)[1], "PTY write timed out")


def request(port, path):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        connection.request("GET", path)
        response = connection.getresponse()
        return response.status, json.loads(response.read())
    finally:
        connection.close()


def eventually(action, predicate, timeout=5, interval=0.005):
    deadline = time.monotonic() + timeout
    while True:
        value = action()
        if predicate(value):
            return value
        require(time.monotonic() < deadline, f"timed out waiting for progress: {value}")
        time.sleep(interval)


def file_size(path):
    try:
        return path.stat().st_size
    except FileNotFoundError:
        return 0


def proc_metrics(pid):
    root = Path(f"/proc/{pid}")
    fields = (root / "stat").read_text().rsplit(") ", 1)[1].split()
    seconds = (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")
    status = (root / "status").read_text()
    rss = int(re.search(r"^VmRSS:\s+(\d+) kB", status, re.M)[1])
    return {"cpu_s": seconds, "rss_kib": rss, "fd_count": len(list((root / "fd").iterdir()))}


def summary(log):
    line = re.search(r"storage summary: (.*)", log)
    require(line, "gateway did not print its shutdown summary")
    return {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", line[1])}


def percentiles(values):
    ordered = sorted(values)
    return {name: ordered[math.ceil(len(ordered) * fraction) - 1]
            for name, fraction in (("p50", .5), ("p95", .95), ("p99", .99), ("max", 1))}


def run_case(args, name, *, seconds=0, rate=0, capacity=256, burst=0, probes=0, soak=False):
    with tempfile.TemporaryDirectory(prefix="gateway-load-") as directory:
        root = Path(directory)
        config = json.loads(args.config.read_text(encoding="utf-8"))
        config["database"]["path"] = "gateway.db"
        config["logging"]["path"] = "gateway.log"
        config["http"].update(enabled=True, host="127.0.0.1", port=0)
        config["iio"]["enabled"] = False
        config["storage"]["queue_capacity"] = capacity
        config_path = root / "gateway.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")
        database_path = root / "gateway.db"
        wal_path = root / "gateway.db-wal"
        log_path = root / "gateway.log"
        master, slave = pty.openpty()
        os.set_blocking(master, False)
        metrics = []
        latencies = []
        with (root / "stderr.log").open("wb") as stderr:
            gateway = subprocess.Popen([args.binary, "--config", config_path, "--serial", os.ttyname(slave)],
                                       cwd=root, stdout=subprocess.DEVNULL, stderr=stderr)
            try:
                def ready():
                    require(gateway.poll() is None, f"gateway exited early: {gateway.returncode}")
                    log = log_path.read_text(encoding="utf-8") if log_path.exists() else ""
                    return (re.search(r"HTTP listening on 127\.0\.0\.1:(\d+)", log)
                            if "serial opened and configured:" in log else None)

                port = int(eventually(ready, bool)[1])
                started = time.monotonic()

                def measure(emitted):
                    status, health = request(port, "/health")
                    require(status in (200, 503) and health["storage_healthy"], health)
                    row = {"elapsed_s": round(time.monotonic() - started, 4), "emitted": emitted,
                           "database_bytes": file_size(database_path), "wal_bytes": file_size(wal_path),
                           "queue_depth": health["queue_depth"], "committed": health["committed"],
                           "rejected": health["rejected"], **proc_metrics(gateway.pid)}
                    metrics.append(row)
                    if soak:
                        with (args.output / "soak-progress.jsonl").open("a", encoding="utf-8") as progress:
                            progress.write(json.dumps(row) + "\n")
                    return row

                if probes:
                    emitted = probes
                    for sequence in range(1, emitted + 1):
                        before = time.monotonic_ns()
                        send(master, frame(sequence))
                        eventually(lambda: request(port, "/samples/latest"),
                                   lambda value: value[0] == 200 and value[1]["seq"] == sequence,
                                   interval=0.001)
                        latencies.append(round((time.monotonic_ns() - before) / 1000, 1))
                elif burst:
                    emitted = burst
                    for first in range(1, emitted + 1, 32):
                        send(master, b"".join(frame(i) for i in range(first, min(first + 32, emitted + 1))))
                else:
                    emitted = seconds * rate
                    next_metrics = started
                    for sequence in range(1, emitted + 1):
                        due = started + (sequence - 1) / rate
                        delay = due - time.monotonic()
                        if delay > 0:
                            time.sleep(delay)
                        send(master, frame(sequence))
                        if time.monotonic() >= next_metrics:
                            row = measure(sequence)
                            next_metrics += 15 if soak else 1
                            if soak:
                                print(f"soak {row['elapsed_s']:.0f}/{seconds}s: {row['committed']} committed, "
                                      f"{row['rejected']} rejected, RSS {row['rss_kib']} KiB, fd {row['fd_count']}", flush=True)

                input_elapsed = time.monotonic() - started
                def drained(value):
                    health = value[1]
                    return (health["accepted"] + health["rejected"] == emitted
                            and health["accepted"] == health["committed"])

                eventually(lambda: request(port, "/health"), drained, timeout=12)
                end_to_end = time.monotonic() - started
                measure(emitted)
                before_stop = time.monotonic()
                gateway.send_signal(signal.SIGTERM)
                require(gateway.wait(timeout=6) == 0, f"unexpected shutdown code {gateway.returncode}")
                shutdown_ms = (time.monotonic() - before_stop) * 1000
                counts = summary(log_path.read_text(encoding="utf-8"))
                require(counts["accepted"] + counts["rejected"] == emitted, counts)
                require(counts["accepted"] == counts["committed"] and counts["failed"] == counts["abandoned"] == 0, counts)
                require(counts["peak"] <= capacity, counts)
                with sqlite3.connect(database_path) as database:
                    checked = database.execute("PRAGMA quick_check").fetchone()
                    rows, unique = database.execute("SELECT count(*), count(DISTINCT seq) FROM sensor_samples").fetchone()
                    journal_mode = database.execute("PRAGMA journal_mode").fetchone()[0]
                require(checked == ("ok",) and rows == unique == counts["committed"], (checked, rows, unique, counts))
                if soak:
                    window = [row for row in metrics if row["elapsed_s"] >= min(30, seconds / 2)]
                    require(counts["rejected"] == 0 and rows == emitted, counts)
                    require(max(row["fd_count"] for row in window) - min(row["fd_count"] for row in window) <= 2, window)
                    require(max(row["rss_kib"] for row in window) - min(row["rss_kib"] for row in window) <= 8192, window)
                result = {"name": name, "requested_rate": rate, "planned_seconds": seconds,
                          "capacity": capacity, "emitted": emitted, "input_elapsed_s": input_elapsed,
                          "drained_elapsed_s": end_to_end, "commits_per_second": rows / end_to_end,
                          "shutdown_ms": shutdown_ms, "counts": counts, "sqlite_rows": rows,
                          "sqlite_journal_mode": journal_mode, "sqlite_quick_check": checked[0], "metrics": metrics}
                if latencies:
                    result.update(latency_us=percentiles(latencies), latency_raw_us=latencies)
                print(f"{name}: {rows}/{emitted} committed, {counts['rejected']} rejected, queue peak {counts['peak']}", flush=True)
                return result
            except Exception:
                if log_path.exists():
                    print(log_path.read_text(encoding="utf-8")[-4000:], flush=True)
                print((root / "stderr.log").read_text(errors="replace")[-3000:], flush=True)
                raise
            finally:
                if gateway.poll() is None:
                    gateway.kill()
                    gateway.wait(timeout=3)
                os.close(master)
                os.close(slave)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=("performance", "soak"))
    parser.add_argument("--binary", required=True, type=Path)
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--revision", required=True)
    parser.add_argument("--seconds", type=int, help="seconds per paced run, or total soak duration")
    args = parser.parse_args()
    args.binary = args.binary.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    if args.seconds is not None and args.seconds < 1:
        parser.error("--seconds must be positive")
    metadata = {"revision": args.revision, "binary_sha256": hashlib.sha256(args.binary.read_bytes()).hexdigest(),
                "arch": platform.machine(), "kernel": platform.release(), "os": platform.freedesktop_os_release().get("PRETTY_NAME", "Linux")
                if hasattr(platform, "freedesktop_os_release") else "Linux", "python_sqlite": sqlite3.sqlite_version,
                "assumed_build_mode": "Release", "storage": "one SQLite commit per row; production settings unchanged"}
    if args.profile == "performance":
        results = [run_case(args, f"paced-{rate}-{repetition}", seconds=args.seconds or 5, rate=rate)
                   for rate in (100, 500, 1000) for repetition in range(1, 4)]
        results.append(run_case(args, "single-outstanding-latency", probes=50))
        results.extend(run_case(args, f"burst-capacity-{capacity}-{repetition}", capacity=capacity, burst=4096)
                       for capacity in (16, 256) for repetition in range(1, 4))
    else:
        (args.output / "soak-progress.jsonl").write_text("", encoding="utf-8")
        results = [run_case(args, "soak-20hz", seconds=args.seconds or 900, rate=20, soak=True)]
    (args.output / f"{args.profile}.json").write_text(json.dumps({"environment": metadata, "runs": results}, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
