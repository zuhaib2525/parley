<a href="https://zuhaib2525.github.io/parley/"><img src="docs/storm.webp" width="100%" alt="Lightning strikes a lighthouse. The other two elect a new leader, and the damaged log of a third is repaired."></a>

# parley

**[Strike the servers yourself](https://zuhaib2525.github.io/parley/).** The page runs the C++ of this
repository, compiled for the browser. Each lighthouse is a server and the stack beside it is its log.

**In one minute.** Servers die, cables break and disks go bad, and still a bank may not forget a
payment. So several servers keep the same data, and a write counts only when most of them have it. If
the leader dies, the others elect a new one. If a disk goes bad, the server notices what is missing
and gets it back from the others. This has been tested against 1.78 million simulated crashes and
2.5 million destroyed disk sectors.

A replicated key-value store in C++20 that survives crashes, network splits and damaged disks.

Three or five servers keep the same data. As long as a majority of them is up and connected,
everything works, and every answer is as if there were only one server. That much is
[Raft](https://raft.github.io/raft.pdf). Raft assumes, however, that a disk returns what was
written to it, and real disks sometimes do not. parley notices the damage, works out exactly which
entries are affected, and gets them back from the other servers. It does this without ever
forgetting that it had promised to keep them.

There are no dependencies. All of it runs in a simulator in which every disaster can be repeated
from a number.

```
$ build/parley-sim --replay 166
    0.000  node 0 starts
    0.000  node 1 starts
    0.000  node 2 starts
    0.126  node 0 leads in term 1
    0.261  node 2 leads in term 2
    0.373  node 0 crashes
    1.888  node 2 crashes while writing
    3.239  disk of node 2 rots
    3.372  network cut
    5.050  everything is repaired
    5.050  node 0 starts
    5.050  node 2 starts with damage
    5.135  node 1 leads in term 3
nothing went wrong
```

## Why a damaged disk is not like a crash

After a crash, the end of the log may be incomplete. That is normal, and the usual reaction is to
cut the log at the first entry with a wrong checksum. If the entry is wrong because the disk has
gone bad, this throws away something that the server has already confirmed. The next election can
then make the loss permanent on every server.
[Alagappan et al.](https://www.usenix.org/conference/fast18/presentation/alagappan) found in 2018
that most systems they examined react in this or a similarly harmful way.

parley can tell the two apart because it writes the data first, waits for the disk, and only then
writes a small header with the entry's number, term and checksum. A header without its data means
that the disk has lost something, since no crash can cause this. By Raft's rules, number and term
determine what the entry was, so any server that has an entry with the same two can supply it.
Until then the server votes as if it still had the entry, and does not try to become the leader.
[DESIGN.md](docs/DESIGN.md) has the details.

## Does it work?

**In the simulator.** Time, network and disks are simulated and everything follows from one
number. Messages get lost, doubled, delayed and reordered. Links fail in one or both directions.
Servers stop in the middle of a write, and then each sector that was not synced may or may not
have arrived. Sectors rot. Servers freeze and wake up again without having noticed. New leaders
die within milliseconds. All the while, clients send commands and note what they are told.

| | |
| --- | ---: |
| Runs without a failure | 150,000 |
| Crashes, some of them in the middle of a write | 1,783,551 |
| Times the network was cut | 314,174 |
| Sectors that went bad | 2,546,306 |
| Starts with damaged data | 300,020 |
| Answers that were checked | 85,515,291 |

That is 46 days of simulated time in 22 minutes on two processors.

After each run, a checker looks for an order of all commands that explains every answer, which is
the definition of [linearizability](https://cs.brown.edu/~mph/HerlihyW90/p463-herlihy.pdf). The
simulation also checks that there is one leader per term, that a new leader has everything that
was agreed on before, and that all servers end up the same and answer again once the faults stop.

**With bugs put in on purpose.** A simulator that finds nothing may just be bad at it. So
`bench/planted_bugs.py` puts 18 mistakes into the code, one at a time.

| Mistake | Found after | |
| --- | ---: | ---: |
| Votes are sent before they are on the disk | 38 runs | 0.6 s |
| A node votes twice in a term | 40 runs | 0.6 s |
| Votes are given without comparing logs | 1 run | 0.0 s |
| Entries of earlier terms are committed by counting copies | 1,773 runs | 28.5 s |
| A command that is sent again is carried out again | 4 runs | 0.1 s |
| An old message cuts off newer entries | 1 run | 0.3 s |
| A follower believes the commit index without checking its own log | 10 runs | 0.1 s |
| A leader answers reads without asking the others | 9,765 runs | 163.0 s |
| A new leader answers reads before it knows what is committed | 3 runs | 0.1 s |
| A snapshot replaces newer entries as well | 72 runs | 1.1 s |
| Snapshots forget which commands were carried out | 5 runs | 0.1 s |
| The log is cut at the first damaged entry | 1 run | 0.0 s |
| There is one copy of the vote | 1 run | 0.0 s |
| Headers are written before the data is safe | 6 runs | 0.1 s |
| Leftovers of a replaced log are taken for a part of the new one | 4,590 runs | 73.9 s |
| Damage after the end of the log is taken for a lost entry | 55 runs | 0.9 s |
| Nobody can rebuild a snapshot because nobody knows it was committed | 20,963 runs | 348.7 s |
| The leader does not know it either | 14,718 runs | 244.3 s |

The fourth is the one from Figure 8 of the Raft paper. At first the simulator did not find it.
It took two changes: batches that are sometimes tiny, and leaders that fall silent right after
they have won. The last three are not invented. They were in
parley until the simulator found them, one of them only after 63,754 runs.

**With real servers.** `tests/cluster_test.py` starts three processes, kills them with `kill -9`,
overwrites parts of their logs, and checks the answers in the same way. In one
minute with 58 kills and 15 damaged logs, clients got 1,493,630 answers without a contradiction and
never waited longer than 0.9 seconds.

## Speed

Three servers and the clients together on a virtual machine with two processors, median of three
runs. Every write is synced by a majority before it is confirmed.

| Clients | Value | Work | Per second | Median | 99% |
| ---: | ---: | --- | ---: | ---: | ---: |
| 1 | 256 B | writes | 2,272 | 0.39 ms | 1.32 ms |
| 16 | 256 B | writes | 20,516 | 0.71 ms | 2.11 ms |
| 256 | 256 B | writes | 75,319 | 3.20 ms | 7.34 ms |
| 256 | 256 B | half reads | 93,120 | 2.62 ms | 5.23 ms |
| 256 | 256 B | reads | 291,808 | 0.85 ms | 1.54 ms |
| 1,000 | 1,024 B | writes | 51,874 | 19.07 ms | 35.80 ms |

The disk of this machine takes only 62 µs for a sync, which is fast. Expect less with a slower one.

For scale: `etcdctl check perf --load xl`, the load test that comes with etcd, has 1,000 clients
that write 1,024 bytes each. On the same machine it reports 4,603 writes per second for three
servers of etcd 3.5.17. This is not a race between equals. etcd keeps old versions, has
transactions, leases and watches, stores its data on disk and talks gRPC, and its test needs more of
the two processors for itself. It shows that parley is not slow, and not that etcd is.

## Use

```
cmake -S . -B build && cmake --build build
build/parley-server 0 data0 localhost:7000 localhost:7001 localhost:7002 &
build/parley-server 1 data1 localhost:7000 localhost:7001 localhost:7002 &
build/parley-server 2 data2 localhost:7000 localhost:7001 localhost:7002 &
build/parley-client localhost:7000,localhost:7001,localhost:7002 put greeting hello
build/parley-client localhost:7000,localhost:7001,localhost:7002 get greeting
```

To watch it, open `docs/index.html` in a browser. It needs neither a server nor the internet.

It needs a compiler with C++20 and runs on Linux and macOS, on x86-64 and ARM64.

```
ctest --test-dir build                                          # all tests
build/parley-sim --runs 100000                                  # as many disasters as you like
bench/planted_bugs.py                                           # can they be found?
tests/cluster_test.py build 60                                  # a minute with real servers
```

## What is missing

* Servers cannot be added or removed while the cluster runs. That is a protocol of its own.
* All data has to fit into memory, and writing a snapshot stops the server while it lasts.
* The connections are neither encrypted nor authenticated. Do not put this on the internet.
* If the disk forgets something without a trace, for example by going back to an older state as a
  whole, parley cannot know. It detects damage, not lies.
* The results of the last command of each client are kept forever.

This is a place to study how such a system is built and tested. For production there is
[etcd](https://etcd.io).
