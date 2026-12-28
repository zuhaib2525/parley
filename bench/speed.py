#!/usr/bin/env python3
"""Measures three servers on this machine, and etcd with its own load test if it is there.

    bench/speed.py BUILD-DIRECTORY [--etcd DIRECTORY] [--output FILE]
"""

import argparse
import json
import os
import pathlib
import platform
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "tests"))
from cluster_test import Cluster, free_ports  # noqa: E402


def sync_time(directory):
    """Median time in microseconds to append 256 bytes and wait for the disk."""
    times = []
    with open(pathlib.Path(directory) / "probe", "wb", buffering=0) as file:
        for _ in range(500):
            began = time.perf_counter()
            file.write(b"x" * 256)
            os.fdatasync(file.fileno()) if hasattr(os, "fdatasync") else os.fsync(file.fileno())
            times.append((time.perf_counter() - began) * 1e6)
    return round(sorted(times)[len(times) // 2])


def measure_parley(programs, seconds):
    rows = []
    for clients, size, reads in [(1, 256, 0), (16, 256, 0), (256, 256, 0), (256, 256, 50), (256, 256, 100), (1000, 1024, 0)]:
        runs = []
        for _ in range(3):
            with tempfile.TemporaryDirectory(dir=".") as home:
                cluster = Cluster(home, programs=programs, snapshot_every=1_000_000_000)
                output = cluster.run("load", clients, seconds, size, reads).stdout
                runs.append(json.loads(output))
                for i in range(3):
                    cluster.kill(i)
        rows.append(sorted(runs, key=lambda run: run["per_second"])[1])
        print(rows[-1], flush=True)
    return rows


def measure_etcd(directory):
    """`etcdctl check perf` with 1,000 clients that try to write 15,000 times a second."""
    runs = []
    for _ in range(3):
        with tempfile.TemporaryDirectory(dir=".") as home:
            ports = free_ports(6)
            peers = ",".join(f"n{i}=http://127.0.0.1:{ports[i]}" for i in range(3))
            servers = [
                subprocess.Popen(
                    [f"{directory}/etcd", "--name", f"n{i}", "--data-dir", f"{home}/{i}"]
                    + ["--listen-peer-urls", f"http://127.0.0.1:{ports[i]}"]
                    + ["--initial-advertise-peer-urls", f"http://127.0.0.1:{ports[i]}"]
                    + ["--listen-client-urls", f"http://127.0.0.1:{ports[3 + i]}"]
                    + ["--advertise-client-urls", f"http://127.0.0.1:{ports[3 + i]}"]
                    + ["--initial-cluster", peers, "--log-level", "error"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
                for i in range(3)
            ]
            time.sleep(5)
            endpoints = ",".join(f"127.0.0.1:{port}" for port in ports[3:])
            command = [f"{directory}/etcdctl", "--endpoints", endpoints, "check", "perf", "--load", "xl"]
            result = subprocess.run(command, capture_output=True, text=True)
            output = result.stdout + result.stderr
            for server in servers:
                server.kill()
                server.wait()
        rate = re.search(r"(\d+) writes/s", output)
        runs.append({"per_second": int(rate[1]) if rate else None, "output": output.strip().split("\r")[-1].split("\n")[-6:]})
        print(runs[-1], flush=True)
    return runs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("build")
    parser.add_argument("--seconds", type=int, default=8)
    parser.add_argument("--etcd")
    parser.add_argument("--output")
    options = parser.parse_args()
    if options.output:
        pathlib.Path(options.output).parent.mkdir(parents=True, exist_ok=True)
    report = {
        "machine": f"{platform.system()} {platform.machine()}, {os.cpu_count()} processors",
        "microseconds to write 256 bytes and sync": sync_time("."),
        "parley": measure_parley(pathlib.Path(options.build).resolve(), options.seconds),
    }
    if options.etcd:
        report["etcd check perf --load xl"] = measure_etcd(options.etcd)
    if options.output:
        pathlib.Path(options.output).write_text(json.dumps(report, indent=1) + "\n")


if __name__ == "__main__":
    main()
