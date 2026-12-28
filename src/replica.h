#pragma once

#include <deque>
#include <random>
#include <set>
#include <vector>

#include "types.h"

namespace parley {

// The consensus protocol of one node: Raft with pre-votes, linearizable reads and the repair of
// damaged logs. It does no input or output and reads no clock. The host feeds it messages and
// ticks, and carries out what Take() returns.
class Replica {
 public:
  struct Config {
    NodeId id = 0;
    uint32_t nodes = 3;
    int election_ticks = 10;  // Timeouts are drawn from this to twice this.
    int heartbeat_ticks = 2;
    size_t batch = 1024;  // Entries in one message.
    uint64_t seed = 0;
  };

  // What was found on the disk.
  struct Recovered {
    Ballot ballot;
    Index snapshot_index = 0;
    Term snapshot_term = 0;
    bool snapshot_damaged = false;
    std::vector<Slot> log;  // Starts after the snapshot.
  };

  struct Work {
    std::vector<Message> early;  // May be sent at once.

    // To be made durable, in this order.
    std::optional<Ballot> ballot;
    std::optional<Snapshot> install;  // Replaces everything up to its index.
    Index append_from = 0;            // If not 0, the log from here on is replaced by Log().
    std::vector<Index> repaired;

    // To be done after Persisted() has been called.
    std::vector<Message> messages;
    std::vector<NodeId> need_snapshot;  // Nodes to send a snapshot of the current state to.
    std::vector<std::pair<uint64_t, Index>> reads;  // May be answered once the index is applied.
    std::vector<uint64_t> dropped_reads;            // Have to be tried at another node.
  };

  Replica(const Config& config, Recovered recovered);

  void Tick();
  void Receive(const Message& message);

  // Returns the index at which the data will be, unless another leader takes over before it is
  // committed. Only a leader accepts anything.
  std::optional<Index> Propose(std::string data);

  // Asks for permission to read the current state. The answer comes as Work::reads, once a
  // majority has confirmed that no other leader was elected before the call.
  bool Read(uint64_t token);

  Work Take();
  void Persisted();

  // Everything up to here may be applied to the state machine.
  Index Applicable() const;

  // Forgets entries that a snapshot of the host covers.
  void Compact(Index upto);

  bool leads() const { return role_ == Role::kLeader; }
  NodeId leader() const { return leader_; }
  Term term() const { return ballot_.term; }
  Index commit() const { return commit_; }
  Index first() const { return floor_ + 1; }
  Index last() const { return floor_ + log_.size(); }
  const Slot& at(Index index) const { return log_[index - floor_ - 1]; }
  std::optional<Term> TermAt(Index index) const;
  bool damaged() const { return snapshot_damaged_ || !damaged_.empty(); }

 private:
  enum class Role { kFollower, kPreCandidate, kCandidate, kLeader };

  struct Peer {
    Index match = 0;
    Index next = 1;
    uint64_t probe = 0;
    bool heard = false;     // Since the last check for a majority.
    bool progress = false;  // Since the last heartbeat.
    int quiet = 0;          // Ticks until another snapshot or repair may be sent.
  };

  uint32_t Majority() const { return config_.nodes / 2 + 1; }
  bool UpToDate(const Message& candidate) const;
  Index FirstDamaged() const;

  void Follow(Term term, NodeId leader);
  void Campaign(Role role);
  void Lead();
  void ResetTimer();
  void Fetch();

  void OnVote(const Message& m);
  void OnVoteReply(const Message& m);
  void OnAppend(const Message& m);
  void OnAppendReply(const Message& m);
  void OnSnapshot(const Message& m);
  void OnFetch(const Message& m);
  void LearnCommitted(const Message& m);

  void Broadcast();
  void SendAppend(NodeId to, Index next, bool resend);
  void Reply(const Message& to, bool ok, Index index, Index hint = 0);
  Message Make(Message::Type type, NodeId to) const;
  void Store(Index index, const Entry& entry);
  void AdvanceCommit();
  void AdvanceReads();

  Config config_;
  std::mt19937_64 random_;

  Ballot ballot_;
  Role role_ = Role::kFollower;
  NodeId leader_ = kNobody;
  std::set<NodeId> votes_;
  int elapsed_ = 0;
  int timeout_ = 0;

  std::deque<Slot> log_;  // Entries from floor_ + 1 on.
  Index floor_ = 0;
  Term floor_term_ = 0;
  Index commit_ = 0;
  Index persisted_ = 0;
  std::set<Index> damaged_;
  bool snapshot_damaged_ = false;

  // Only used while leading.
  std::vector<Peer> peers_;
  Index term_start_ = 0;
  uint64_t probe_ = 0;
  struct PendingRead {
    uint64_t token;
    uint64_t probe;
    Index index;
  };
  std::deque<PendingRead> reads_;
  bool probe_wanted_ = false;

  Work work_;
  std::vector<Message> appends_;
};

}  // namespace parley
