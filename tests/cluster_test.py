#!/usr/bin/env python3
"""Real processes, sockets and files: nodes are killed and their files are damaged while clients
check every answer they get."""

import os
import pathlib
import random
import signal
import socket
import subprocess
import sys
import tempfile
import time


def free_ports(count):
    sockets = [socket.socket() for _ in range(count)]
    for s in sockets:
        s.bind(("127.0.0.1", 0))
    ports = [s.getsockname()[1] for s in sockets]
    for s in sockets:
        s.close()
    return ports


class Cluster:
    def __init__(self, home, programs, nodes=3, snapshot_every=3000):
        self.programs = programs
        self.snapshot_every = snapshot_every
        self.home = pathlib.Path(home)
        self.addresses = [f"127.0.0.1:{port}" for port in free_ports(nodes)]
        self.processes = [None] * nodes
        for i in range(nodes):
            self.start(i)

    def start(self, i):
        self.processes[i] = subprocess.Popen(
            [self.programs / "parley-server", str(i), self.home / str(i), *self.addresses],
            env=os.environ | {"PARLEY_SNAPSHOT_EVERY": str(self.snapshot_every)},
            stdout=subprocess.DEVNULL,
            stderr=open(self.home / f"log-{i}", "a"),
        )

    def kill(self, i):
        self.processes[i].send_signal(signal.SIGKILL)
        self.processes[i].wait()

    def client(self, *arguments):
        return [self.programs / "parley-client", ",".join(self.addresses), *map(str, arguments)]

    def run(self, *arguments):
        return subprocess.run(self.client(*arguments), capture_output=True, text=True, timeout=180)


def damage(directory):
    """Overwrites a piece in the middle of the log, like a disk that has lost a sector."""
    log = max(directory.glob("log-*"), key=lambda path: path.stat().st_size)
    size = log.stat().st_size
    if size < 2000:
        return False
    with open(log, "r+b") as file:
        file.seek(size // 2)
        file.write(os.urandom(512))
    return True


def main():
    programs = pathlib.Path(sys.argv[1])
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 12
    random.seed(1)
    with tempfile.TemporaryDirectory() as home:
        cluster = Cluster(home, programs)
        try:
            assert cluster.run("put", "greeting", "hello").returncode == 0
            assert cluster.run("append", "greeting", " world").returncode == 0
            assert cluster.run("get", "greeting").stdout == "hello world\n"
            assert cluster.run("swap", "greeting", "hello", "bye").returncode == 1
            assert cluster.run("get", "nothing").returncode == 1

            check = subprocess.Popen(cluster.client("check", 16, seconds), stdout=subprocess.PIPE, text=True)
            kills = damaged = 0
            while check.poll() is None:
                time.sleep(random.uniform(0.3, 1.0))
                victims = random.sample(range(3), random.choice([1, 1, 1, 2, 3]))
                for i in victims:
                    cluster.kill(i)
                    kills += 1
                # The others still have what is damaged here.
                if random.random() < 0.5:
                    damaged += damage(cluster.home / str(victims[0]))
                time.sleep(random.uniform(0, 0.5))
                for i in victims:
                    cluster.start(i)
                time.sleep(random.uniform(0.5, 1.5))
            print(f"{kills} kills, {damaged} damaged logs")
            print(check.stdout.read().strip())
            assert check.returncode == 0
            assert cluster.run("get", "greeting").stdout == "hello world\n"
            for i in range(3):
                assert cluster.processes[i].poll() is None, (cluster.home / f"log-{i}").read_text()
        finally:
            for i, process in enumerate(cluster.processes):
                if process.poll() is None:
                    cluster.kill(i)
        repairs = sum((cluster.home / f"log-{i}").read_text().count("damaged") for i in range(3))
        print(f"{repairs} starts with damaged data")


if __name__ == "__main__":
    main()
