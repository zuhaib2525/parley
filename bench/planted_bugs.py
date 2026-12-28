#!/usr/bin/env python3
"""Plants bugs in the code and measures how long the simulator takes to find each.

    bench/planted_bugs.py [--runs N] [--output FILE]

Each bug is a change to one place in a copy of the source. Most of them are mistakes that
real systems have shipped or that are named in the literature on Raft.
"""

import argparse
import json
import pathlib
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
SOURCES = ["codec", "replica", "storage", "store", "node"]

BUGS = [
    (
        "votes are sent before they are on the disk",
        "node.cc",
        "  Persist(&work);\n  replica_.Persisted();\n  for (Message& m : work.messages) send_(std::move(m));\n",
        "  for (Message& m : work.messages) send_(std::move(m));\n  Persist(&work);\n  replica_.Persisted();\n",
    ),
    (
        "a node votes twice in a term",
        "replica.cc",
        "ok = ok && (ballot_.vote == kNobody || ballot_.vote == m.from);",
        "",
    ),
    (
        "votes are given without comparing logs",
        "replica.cc",
        "  Term mine = *TermAt(last());\n  return ",
        "  Term mine = *TermAt(last());\n  return true || ",
    ),
    (
        "entries of earlier terms are committed by counting copies",
        "replica.cc",
        "if (index > commit_ && TermAt(index) == ballot_.term)",
        "if (index > commit_)",
    ),
    (
        "a command that is sent again is carried out again",
        "store.cc",
        "if (c.number <= session.number) return session.result;",
        "",
    ),
    (
        "an old message cuts off newer entries",
        "replica.cc",
        "if (have && *have != m.entries[i].term) {",
        "if (have && index > commit_) {",
    ),
    (
        "a follower believes the commit index without checking its own log",
        "replica.cc",
        "std::min(m.commit, index)",
        "std::min(m.commit, last())",
    ),
    (
        "a leader answers reads without asking the others",
        "replica.cc",
        "confirmed.push_back(id == config_.id ? probe_ : peers_[id].probe);",
        "confirmed.push_back(probe_);",
    ),
    (
        "a new leader answers reads before it knows what is committed",
        "replica.cc",
        "std::max(commit_, term_start_)",
        "commit_",
    ),
    (
        "a snapshot replaces newer entries as well",
        "replica.cc",
        "    if (TermAt(m.index) == m.index_term) {\n      log_.erase",
        "    if (false) {\n      log_.erase",
    ),
    (
        "snapshots forget which commands were carried out",
        "store.cc",
        "  w.Put<uint64_t>(sessions_.size());\n  for (const auto& [client, session] : sessions_) {",
        "  w.Put<uint64_t>(0);\n  for (const auto& [client, session] : decltype(sessions_){}) {",
    ),
    (
        "the log is cut at the first damaged entry",
        "storage.cc",
        "    found->log.push_back(std::move(entry));\n",
        "    if (!entry.data) {\n      headers_.pop_back();\n      break;\n    }\n    found->log.push_back(std::move(entry));\n",
    ),
    (
        "there is one copy of the vote",
        "storage.cc",
        "  for (uint64_t copy : {0, 1}) {\n    disk_->Write(kState",
        "  for (uint64_t copy : {0}) {\n    disk_->Write(kState",
    ),
    (
        "headers are written before the data is safe",
        "storage.cc",
        "    disk_->Write(log, end_, data);\n    disk_->Sync(log);\n",
        "    disk_->Write(log, end_, data);\n",
    ),
    (
        "leftovers of a replaced log are taken for a part of the new one",
        "storage.cc",
        "      if (h.term_before != term) break;\n",
        "",
    ),
    (
        "damage after the end of the log is taken for a lost entry (found this way)",
        "storage.cc",
        "!a && !b && (Blank(one) || Blank(two))",
        "Blank(one) && Blank(two)",
    ),
    (
        "nobody can rebuild a snapshot because nobody knows it was committed (found this way)",
        "replica.cc",
        "  if (m.index == 0) LearnCommitted(m);\n",
        "",
    ),
    (
        "the leader does not know it either (found this way)",
        "replica.cc",
        "  if (m.wants_snapshot) LearnCommitted(m);\n",
        "",
    ),
]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--runs", type=int, default=20000)
    parser.add_argument("--output")
    parser.add_argument("--only", default="", help="part of the name of a bug")
    options = parser.parse_args()

    rows = []
    missed = 0
    for name, file, old, new in BUGS:
        if options.only not in name:
            continue
        with tempfile.TemporaryDirectory() as directory:
            copy = pathlib.Path(directory)
            for part in ("src", "sim"):
                (copy / part).mkdir()
                for path in (ROOT / part).iterdir():
                    text = path.read_text()
                    if part == "src" and path.name == file:
                        assert text.count(old) == 1, f"{name}: the code has changed"
                        text = text.replace(old, new)
                    (copy / part / path.name).write_text(text)
            files = [str(copy / "src" / f"{s}.cc") for s in SOURCES]
            files += [str(copy / "sim" / f"{s}.cc") for s in ("disk", "linear", "world", "main")]
            program = str(copy / "sim-with-bug")
            subprocess.run(["c++", "-std=c++20", "-O2", "-w", *files, "-o", program, "-pthread"], check=True)
            began = time.time()
            command = [program, "--runs", str(options.runs), "--threads", "1"]
            result = subprocess.run(command, capture_output=True, text=True)
            seconds = time.time() - began
        found = result.returncode != 0
        missed += not found
        seed, _, symptom = result.stdout.split("\n")[0].partition(": ") if found else ("", "", "")
        if found and not seed.startswith("seed"):
            seed, symptom = "", result.stderr.strip().split("\n")[-1][-120:]
        runs = int(seed.split()[1]) if seed else None
        rows.append({"bug": name, "found": found, "runs": runs, "seconds": round(seconds, 2), "symptom": symptom})
        print(f"{'found' if found else 'MISSED':7}{seconds:7.1f} s  {runs or '-':>6}  {name}\n{'':25}{symptom}", flush=True)
    if options.output:
        pathlib.Path(options.output).write_text(json.dumps(rows, indent=1) + "\n")
    sys.exit(missed > 0)


if __name__ == "__main__":
    main()
