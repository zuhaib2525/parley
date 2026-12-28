# Design

## Parts

| | |
| --- | --- |
| `src/replica` | The protocol. It has no input or output, no clock and no threads. Messages and ticks go in, messages and things to write come out. |
| `src/storage` | The files. Knows what a crash can do and what only damage can do. |
| `src/node` | Connects the two with the stored data and answers clients. |
| `src/disk.h` | What storage needs from an operating system. There is a real one and a simulated one. |
| `server/` | Sockets and a loop around a node. |
| `sim/` | A world around several nodes, and the checker for the answers. |
| `web/` | The live page. The nodes and the simulated disks are compiled to WebAssembly. |

The server and the simulator run the same node. What only the server has is the network code and
the few system calls in `disk.cc`. These are tested by the real cluster.

## The protocol

Raft with these additions and decisions.

**Pre-votes.** A server first asks whether it would win, and only then starts a new term. One that
was cut off can so come back without forcing an election on the others.

**Reads.** They do not go through the log. The leader notes the commit index, lets a majority
confirm that it is still the leader, and answers once it has applied that much. A new leader
waits for the first entry of its own term, because before that it does not know what is committed.

**Writing in parallel.** The leader sends entries before its own disk is done with them, and
counts itself only afterwards. This is safe because nothing depends on which majority has an entry.
Its term has to be on disk first.

**Commands that are sent again.** Each client numbers its commands. The number and result of the
last one are part of the replicated data, and so also of the snapshots.

## The files

An entry is in two places. The log has the data. The index has a header with number, term, the
term before, checksum and place of the data. Each block of headers is followed by a copy.

The data is synced before the header is written, and the header before anybody is told.

| What is found | What happened | What to do |
| --- | --- | --- |
| no header | The write was not finished, or never started | The entry does not exist |
| header, data fits | | |
| header, data does not fit | Damage. The data was complete when the header was written | Keep the place, get the data from others |
| one copy of the header is bad | Damage | Use the other and rewrite it |
| one copy is bad, the other is blank | Damage behind the end. A finished write has both | The entry does not exist |
| both copies are bad, the next header is good | Damage | The next header knows the term. As for damaged data |
| both copies of the last header are bad | Damage | Refuse to start, as nobody can say what was promised |

Term and vote are also there twice and are written one after the other, so that a crash can only
affect one of them and damage to one is noticed.

When part of the log is replaced, new headers are written over the old ones, and some of the old
ones may remain behind the new end. The same goes for a write that a crash interrupted. Reading
stops at the first header that names another term before it than there is. A leftover that does fit
is harmless. By the log matching property, an entry's number and term determine the whole log up
to it, so the result is a log that this server really had.

An earlier version also gave each header an epoch that was raised with every change. When this was
broken on purpose, the simulator found nothing wrong, and it turned out that there is nothing to
find. So it was removed.

A snapshot begins a new set of files. The old set is used until the vote file names the new one.

This assumes that a sector of 512 bytes is written completely or not at all, and that damage does
not produce a valid checksum.

## Repair

A server with a damaged entry has two duties that seem to conflict. It has to vote as if it had the
entry, because it may have been needed for the majority that committed it. If it gave its vote to
somebody with a shorter log, the entry could disappear. But it cannot become leader, because a
leader has to be able to send the entry to others.

If there is a leader, it learns about the damage from the reply to any message and sends the entry
again. If there is none, the server asks everybody. This matters when the servers have damage in
different places and none of them could win an election. Then each gets from the others what it
misses.

An entry is only accepted if number and term agree. By the log matching property of Raft there
cannot be two different ones.

If a snapshot is damaged, any server that has applied at least as much can send its own state.
It does not matter who, or in which term, as it consists of committed entries only.

There was a gap here that the simulator found. Server A had lost its snapshot up to entry 220.
Server B had all entries, but had just been restarted and did not know yet that they were
committed. It would have learned this from a leader. There was none, since A had to be repaired
first and B had a damaged entry at its end. So neither could move. The way out is that A already
knows something B does not. A snapshot up to 220 proves that everything up to 220 was committed,
even when its content is gone. A now says so when it asks for help.

The first repair of this was only half of one. After 63,754 runs without a fault, the simulator found
a cluster that had a leader and was stuck in the same way. Both other servers had lost their
snapshots and asked the leader for a new one. It had only just taken office and offered them its
state, which was older than what they had lost. They had told it that they were damaged, but not
what they knew. Now every reply of a server without its snapshot says that, too.

## The simulator

A run has a seed, and all decisions come from one random number generator. The first decisions are
about the character of the run: number of servers, how unreliable the network is, how often
something bad happens, whether snapshots are frequent and whether batches are tiny. Without this,
all runs would be about equally bad in every way, and bugs that need a certain mix would be rare.

**Damage.** Random sectors of random files are overwritten, or a bit in them is flipped. Not
everything is allowed, because if the last good copy of an entry is destroyed, nothing can
bring it back. After each act of destruction the simulator opens copies of all disks and works out
whether they could still put everything together. If not, it takes the damage back.

**The end.** At some point all faults stop and all servers are started. Within 15 simulated seconds
every client must have its answer and all servers must have the same data. Many bugs do not show as
a wrong answer but as a cluster that is stuck.

**The checker** follows Wing and Gong, with the cache that Lowe added. It handles each key by
itself, which is allowed because linearizability is compositional. A command without an answer may
have happened at any later time or not at all.

One of the checks was wrong at first. "A new leader has every committed entry" is only true for
entries that were committed in earlier terms. A server that was frozen can wake up, find the votes
for an old term in its inbox and become leader of a term that is long over. It then lacks newer
entries. This does no harm, because nobody listens to it any more.

## Related work

The idea of repairing a log with the help of the protocol, and the need to tell crashes from
damage, are from [Protocol-Aware Recovery for Consensus-Based Storage](https://www.usenix.org/conference/fast18/presentation/alagappan)
(Alagappan et al., FAST 2018). Testing a distributed system in a deterministic simulation was
made known by FoundationDB, and TigerBeetle uses it together with disk faults. What is here is
my own implementation of these ideas, written to see how small such a system can be and how much
a simulator finds.
