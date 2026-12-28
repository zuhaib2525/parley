#include "replica.h"

#include <algorithm>
#include <cassert>
#include <functional>
#include <utility>

namespace parley {

namespace {

constexpr size_t kMaxBytes = 1 << 20;
constexpr Index kWindow = 8;  // Batches under way to one node.

}  // namespace

Replica::Replica(const Config& config, Recovered recovered)
    : config_(config),
      random_(config.seed * 1000003 + config.id),
      ballot_(recovered.ballot),
      log_(std::make_move_iterator(recovered.log.begin()),
           std::make_move_iterator(recovered.log.end())),
      floor_(recovered.snapshot_index),
      floor_term_(recovered.snapshot_term),
      commit_(recovered.snapshot_index),
      persisted_(last()),
      snapshot_damaged_(recovered.snapshot_damaged),
      peers_(config.nodes) {
  for (Index i = first(); i <= last(); ++i) {
    if (!at(i).data) damaged_.insert(i);
  }
  ResetTimer();
}

std::optional<Term> Replica::TermAt(Index index) const {
  if (index == floor_) return floor_term_;
  if (index < floor_ || index > last()) return std::nullopt;
  return at(index).term;
}

Index Replica::FirstDamaged() const { return damaged_.empty() ? last() + 1 : *damaged_.begin(); }

Index Replica::Applicable() const {
  return snapshot_damaged_ ? 0 : std::min(commit_, FirstDamaged() - 1);
}

void Replica::ResetTimer() {
  elapsed_ = 0;
  timeout_ = config_.election_ticks + static_cast<int>(random_() % config_.election_ticks);
}

Message Replica::Make(Message::Type type, NodeId to) const {
  Message m;
  m.type = type;
  m.from = config_.id;
  m.to = to;
  m.term = ballot_.term;
  return m;
}

void Replica::Follow(Term term, NodeId leader) {
  if (term > ballot_.term) {
    ballot_ = {term, kNobody};
    work_.ballot = ballot_;
  }
  if (role_ == Role::kLeader) {
    for (const PendingRead& read : reads_) work_.dropped_reads.push_back(read.token);
    reads_.clear();
    probe_wanted_ = false;
  }
  role_ = Role::kFollower;
  leader_ = leader;
}

void Replica::Tick() {
  ++elapsed_;
  if (role_ != Role::kLeader) {
    if (elapsed_ < timeout_) return;
    if (damaged()) {
      // A leader must have every entry, so this node cannot be one yet. Nobody else might be
      // able to win either if this node has the longest log. So it asks everybody for the data.
      leader_ = kNobody;
      role_ = Role::kFollower;
      Fetch();
      ResetTimer();
    } else {
      Campaign(Role::kPreCandidate);
    }
    return;
  }

  for (Peer& peer : peers_) peer.quiet = std::max(0, peer.quiet - 1);
  if (elapsed_ % config_.heartbeat_ticks == 0) {
    for (Peer& peer : peers_) {
      if (!peer.progress) peer.next = peer.match + 1;  // Something must have been lost.
      peer.progress = false;
    }
    probe_wanted_ = true;
  }
  if (elapsed_ >= config_.election_ticks) {
    elapsed_ = 0;
    uint32_t reachable = 1;
    for (Peer& peer : peers_) {
      reachable += peer.heard;
      peer.heard = false;
    }
    // Others may have elected a new leader by now. Clients should not wait for this one.
    if (reachable < Majority()) {
      Follow(ballot_.term, kNobody);
      ResetTimer();
    }
  }
}

void Replica::Fetch() {
  constexpr size_t kAtOnce = 64;
  for (NodeId to = 0; to < config_.nodes; ++to) {
    if (to == config_.id) continue;
    if (snapshot_damaged_) {
      Message m = Make(Message::Type::kFetch, to);
      m.commit = floor_;
      m.index_term = floor_term_;
      work_.messages.push_back(m);
    }
    size_t count = 0;
    for (Index index : damaged_) {
      if (++count > kAtOnce) break;
      Message m = Make(Message::Type::kFetch, to);
      m.index = index;
      m.index_term = at(index).term;
      work_.messages.push_back(m);
    }
  }
}

void Replica::Campaign(Role role) {
  role_ = role;
  leader_ = kNobody;
  votes_ = {config_.id};
  ResetTimer();
  if (role == Role::kCandidate) {
    ballot_ = {ballot_.term + 1, config_.id};
    work_.ballot = ballot_;
  }
  if (votes_.size() >= Majority()) {
    if (role == Role::kPreCandidate) return Campaign(Role::kCandidate);
    return Lead();
  }
  for (NodeId to = 0; to < config_.nodes; ++to) {
    if (to == config_.id) continue;
    // A pre-vote asks for the next term without starting it. A node that was cut off can then
    // come back without forcing an election on the others.
    bool pre = role == Role::kPreCandidate;
    Message m = Make(pre ? Message::Type::kPreVote : Message::Type::kVote, to);
    m.term = ballot_.term + pre;
    m.index = last();
    m.index_term = *TermAt(last());
    work_.messages.push_back(m);
  }
}

void Replica::Lead() {
  role_ = Role::kLeader;
  leader_ = config_.id;
  elapsed_ = 0;
  peers_.assign(config_.nodes, Peer{});
  for (Peer& peer : peers_) {
    peer.next = last() + 1;
    peer.heard = true;
  }
  probe_ = 0;
  probe_wanted_ = true;
  // Entries of earlier terms are only committed by one of this term on top of them.
  term_start_ = last() + 1;
  Store(term_start_, {ballot_.term, ""});
}

bool Replica::UpToDate(const Message& candidate) const {
  Term mine = *TermAt(last());
  return candidate.index_term > mine || (candidate.index_term == mine && candidate.index >= last());
}

void Replica::Receive(const Message& m) {
  using Type = Message::Type;

  // Data that was agreed on is the same in every term.
  if (m.type == Type::kFetch) return OnFetch(m);
  if (m.type == Type::kFetched) {
    for (const Entry& entry : m.entries) {
      if (damaged_.contains(m.index) && at(m.index).term == entry.term) Store(m.index, entry);
    }
    return;
  }
  if (m.type == Type::kSnapshot && !m.ok) return OnSnapshot(m);

  bool only_asking = m.type == Type::kPreVote || (m.type == Type::kPreVoteReply && m.ok);
  if (m.term > ballot_.term && !only_asking) {
    Follow(m.term, kNobody);
  } else if (m.term < ballot_.term) {
    // Lets an old leader or candidate know that there is a newer term.
    if (m.type == Type::kPreVote || m.type == Type::kAppend || m.type == Type::kSnapshot) {
      Reply(m, false, 0);
    }
    return;
  }

  switch (m.type) {
    case Type::kPreVote:
    case Type::kVote:
      return OnVote(m);
    case Type::kPreVoteReply:
    case Type::kVoteReply:
      return OnVoteReply(m);
    case Type::kAppend:
    case Type::kSnapshot:
      Follow(m.term, m.from);
      elapsed_ = 0;
      return m.type == Type::kAppend ? OnAppend(m) : OnSnapshot(m);
    case Type::kAppendReply:
      if (role_ == Role::kLeader) OnAppendReply(m);
      return;
    case Type::kFetch:
    case Type::kFetched:
      return;
  }
}

void Replica::Reply(const Message& to, bool ok, Index index, Index hint) {
  using Type = Message::Type;
  Type type = to.type == Type::kPreVote ? Type::kPreVoteReply
              : to.type == Type::kVote  ? Type::kVoteReply
                                        : Type::kAppendReply;
  Message m = Make(type, to.from);
  m.ok = ok;
  // Data on top of a lost snapshot is of no use to a new leader, so it does not count.
  m.index = snapshot_damaged_ ? 0 : index;
  m.hint = hint;
  m.probe = to.probe;
  if (type == Type::kPreVoteReply && ok) m.term = to.term;
  if (type == Type::kAppendReply) {
    m.damaged = damaged_.empty() ? 0 : *damaged_.begin();
    m.wants_snapshot = snapshot_damaged_;
    if (snapshot_damaged_) {
      m.commit = floor_;
      m.index_term = floor_term_;
    }
  }
  work_.messages.push_back(m);
}

void Replica::OnVote(const Message& m) {
  // A damaged entry still counts for comparing logs. This node may have been needed to commit it.
  bool ok = UpToDate(m);
  if (m.type == Message::Type::kPreVote) {
    bool content =
        role_ == Role::kLeader || (leader_ != kNobody && elapsed_ < config_.election_ticks);
    return Reply(m, ok && !content && m.term > ballot_.term, 0);
  }
  ok = ok && (ballot_.vote == kNobody || ballot_.vote == m.from);
  if (ok) {
    if (ballot_.vote == kNobody) {
      ballot_.vote = m.from;
      work_.ballot = ballot_;
    }
    ResetTimer();
  }
  Reply(m, ok, 0);
}

void Replica::OnVoteReply(const Message& m) {
  bool pre = m.type == Message::Type::kPreVoteReply;
  if (role_ != (pre ? Role::kPreCandidate : Role::kCandidate) || !m.ok) return;
  if (pre && m.term != ballot_.term + 1) return;
  votes_.insert(m.from);
  if (votes_.size() < Majority()) return;
  if (pre) {
    Campaign(Role::kCandidate);
  } else {
    Lead();
  }
}

// Puts an entry at the end of the log or in the place of a damaged one.
void Replica::Store(Index index, const Entry& entry) {
  if (index == last() + 1) {
    log_.push_back({entry.term, entry.data});
    if (work_.append_from == 0) work_.append_from = index;
    return;
  }
  log_[index - floor_ - 1].data = entry.data;
  damaged_.erase(index);
  work_.repaired.push_back(index);
}

void Replica::OnAppend(const Message& m) {
  size_t skip = 0;
  Index before = m.index;
  if (before < floor_) {
    // A snapshot has these already.
    skip = std::min<Index>(floor_ - before, m.entries.size());
    before += skip;
    if (before < floor_) return Reply(m, true, before);
  } else if (TermAt(before) != m.index_term) {
    // Point the leader to the start of the term that does not match. It has to go back at
    // least that far.
    Index hint = std::min(before, last() + 1);
    while (hint > first() && hint <= last() && at(hint - 1).term == at(hint).term) --hint;
    return Reply(m, false, 0, std::max(hint, commit_ + 1));
  }

  Index index = before;
  for (size_t i = skip; i < m.entries.size(); ++i) {
    ++index;
    std::optional<Term> have = TermAt(index);
    if (have && *have != m.entries[i].term) {
      assert(index > commit_);
      log_.resize(index - floor_ - 1);
      persisted_ = std::min(persisted_, index - 1);
      damaged_.erase(damaged_.lower_bound(index), damaged_.end());
      std::erase_if(work_.repaired, [&](Index i) { return i >= index; });
      work_.append_from = work_.append_from ? std::min(work_.append_from, index) : index;
      have.reset();
    }
    // The rest of the log is kept if everything fits, since this message may be an old one.
    if (!have || damaged_.contains(index)) Store(index, m.entries[i]);
  }
  commit_ = std::max(commit_, std::min(m.commit, index));
  Reply(m, true, std::min(index, FirstDamaged() - 1));
}

void Replica::OnAppendReply(const Message& m) {
  Peer& peer = peers_[m.from];
  peer.heard = true;
  peer.probe = std::max(peer.probe, m.probe);
  AdvanceReads();
  if (m.wants_snapshot) LearnCommitted(m);

  if (!m.ok) {
    if (m.hint != 0 && m.hint < peer.next) peer.next = std::max(m.hint, peer.match + 1);
    return;
  }
  if (m.index > peer.match) {
    peer.match = m.index;
    peer.next = std::max(peer.next, m.index + 1);
    peer.progress = true;
    AdvanceCommit();
  } else if (peer.match + 1 == peer.next) {
    peer.progress = true;
  }
  if (peer.quiet == 0 && (m.wants_snapshot || (m.damaged != 0 && m.damaged < first()))) {
    work_.need_snapshot.push_back(m.from);
    peer.quiet = config_.election_ticks;
  } else if (m.damaged != 0 && m.damaged >= first() && m.damaged <= last() && peer.quiet == 0) {
    SendAppend(m.from, m.damaged, true);
    peer.quiet = config_.heartbeat_ticks;
  }
}

void Replica::OnSnapshot(const Message& m) {
  // A snapshot only holds what was committed, so it does not matter who sent it.
  bool useful = m.index > commit_ || (snapshot_damaged_ && m.index >= floor_) ||
                (m.index >= FirstDamaged() && m.index > Applicable());
  if (useful && m.index >= floor_) {
    if (TermAt(m.index) == m.index_term) {
      log_.erase(log_.begin(), log_.begin() + static_cast<ptrdiff_t>(m.index - floor_));
      damaged_.erase(damaged_.begin(), damaged_.upper_bound(m.index));
    } else {
      log_.clear();
      damaged_.clear();
    }
    floor_ = m.index;
    floor_term_ = m.index_term;
    snapshot_damaged_ = false;
    commit_ = std::max(commit_, m.index);
    work_.install = Snapshot{m.index, m.index_term, m.snapshot};
    // The host writes the rest of the log together with the snapshot.
    work_.append_from = 0;
    work_.repaired.clear();
  }
  if (m.ok) Reply(m, true, std::min(commit_, FirstDamaged() - 1));
}

// That there was a snapshot proves that everything in it was committed. After a restart this node
// may have all of it and not know that yet, and then nobody could rebuild the state.
void Replica::LearnCommitted(const Message& m) {
  if (m.commit > commit_ && TermAt(m.commit) == m.index_term) commit_ = m.commit;
}

void Replica::OnFetch(const Message& m) {
  if (m.index == 0) LearnCommitted(m);
  if (m.index == 0 || m.index <= floor_) {
    // The host answers with its state. Without a complete one it stays silent.
    if (!snapshot_damaged_) work_.need_snapshot.push_back(m.from);
    return;
  }
  if (TermAt(m.index) != m.index_term || !at(m.index).data) return;
  Message reply = Make(Message::Type::kFetched, m.from);
  reply.index = m.index;
  reply.entries.push_back({m.index_term, *at(m.index).data});
  work_.messages.push_back(std::move(reply));
}

std::optional<Index> Replica::Propose(std::string data) {
  if (role_ != Role::kLeader) return std::nullopt;
  Index index = last() + 1;
  Store(index, {ballot_.term, std::move(data)});
  return index;
}

bool Replica::Read(uint64_t token) {
  if (role_ != Role::kLeader) return false;
  // Before the first entry of its own is committed, a leader does not know what else is.
  reads_.push_back({token, probe_ + 1, std::max(commit_, term_start_)});
  probe_wanted_ = true;
  return true;
}

void Replica::SendAppend(NodeId to, Index next, bool resend) {
  Message m = Make(Message::Type::kAppend, to);
  m.index = next - 1;
  m.index_term = *TermAt(next - 1);
  m.commit = commit_;
  m.probe = probe_;
  size_t bytes = 0;
  for (Index i = next; i <= last() && m.entries.size() < config_.batch && bytes < kMaxBytes; ++i) {
    m.entries.push_back({at(i).term, *at(i).data});
    bytes += at(i).data->size();
  }
  if (!resend) peers_[to].next = next + m.entries.size();
  appends_.push_back(std::move(m));
}

void Replica::Broadcast() {
  bool heartbeat = probe_wanted_;
  if (probe_wanted_) ++probe_;
  probe_wanted_ = false;
  for (NodeId to = 0; to < config_.nodes; ++to) {
    if (to == config_.id) continue;
    Peer& peer = peers_[to];
    if (peer.next < first()) {
      if (peer.quiet == 0) {
        work_.need_snapshot.push_back(to);
        peer.quiet = config_.election_ticks;
      }
      // Something it can refuse, so that it still confirms the leader.
      if (heartbeat) {
        Message m = Make(Message::Type::kAppend, to);
        m.index = floor_;
        m.index_term = floor_term_;
        m.commit = commit_;
        m.probe = probe_;
        appends_.push_back(m);
      }
      continue;
    }
    Index limit = std::min(last(), peer.match + kWindow * config_.batch);
    if (heartbeat || peer.next <= limit) SendAppend(to, peer.next, false);
    while (peer.next <= limit) {
      SendAppend(to, peer.next, false);
    }
  }
  AdvanceReads();
}

void Replica::AdvanceCommit() {
  std::vector<Index> stored;
  for (NodeId id = 0; id < config_.nodes; ++id) {
    stored.push_back(id == config_.id ? persisted_ : peers_[id].match);
  }
  std::ranges::sort(stored, std::greater<>());
  Index index = stored[Majority() - 1];
  // Counting copies is only enough for entries of this term. An older one could still be
  // replaced by a leader that has not seen it.
  if (index > commit_ && TermAt(index) == ballot_.term) commit_ = index;
}

void Replica::AdvanceReads() {
  std::vector<uint64_t> confirmed;
  for (NodeId id = 0; id < config_.nodes; ++id) {
    confirmed.push_back(id == config_.id ? probe_ : peers_[id].probe);
  }
  std::ranges::sort(confirmed, std::greater<>());
  uint64_t probe = confirmed[Majority() - 1];
  while (!reads_.empty() && reads_.front().probe <= probe) {
    work_.reads.emplace_back(reads_.front().token, reads_.front().index);
    reads_.pop_front();
  }
}

Replica::Work Replica::Take() {
  if (role_ == Role::kLeader) Broadcast();
  Work work = std::exchange(work_, {});
  // A leader sends entries while its own disk is still busy with them, and counts itself only
  // when that is done. Its term has to be on disk first, though.
  std::vector<Message>& queue = work.ballot ? work.messages : work.early;
  std::ranges::move(appends_, std::back_inserter(queue));
  appends_.clear();
  return work;
}

void Replica::Persisted() {
  persisted_ = last();
  if (role_ == Role::kLeader) AdvanceCommit();
}

void Replica::Compact(Index upto) {
  if (upto <= floor_) return;
  floor_term_ = *TermAt(upto);
  log_.erase(log_.begin(), log_.begin() + static_cast<ptrdiff_t>(upto - floor_));
  floor_ = upto;
}

}  // namespace parley
