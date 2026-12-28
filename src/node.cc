#include "node.h"

#include <cstdio>
#include <cstdlib>
#include <set>

namespace parley {

std::unique_ptr<Node> Node::Start(const Options& options, Disk* disk, Send send, Answer answer,
                                  std::string* error) {
  Replica::Recovered found;
  std::string snapshot;
  std::optional<Storage> storage = Storage::Open(disk, &found, &snapshot, error);
  if (!storage) return nullptr;
  Index index = found.snapshot_damaged ? 0 : found.snapshot_index;
  std::unique_ptr<Node> node(
      new Node(options, *std::move(storage), std::move(found), std::move(send), std::move(answer)));
  if (!node->store_.Load(snapshot)) {
    *error = "the snapshot has a good checksum but makes no sense";
    return nullptr;
  }
  node->applied_ = index;
  node->snapshot_ = index;
  return node;
}

Node::Node(const Options& options, Storage storage, Replica::Recovered found, Send send,
           Answer answer)
    : options_(options),
      storage_(std::move(storage)),
      replica_(options.replica, std::move(found)),
      send_(std::move(send)),
      answer_(std::move(answer)) {}

void Node::Request(Command command) {
  uint64_t client = command.client;
  uint64_t number = command.number;
  if (command.kind == Command::Kind::kGet) {
    if (!replica_.Read(next_token_)) return Finish(client, number, Response::Status::kNotLeader);
    asked_[next_token_++] = std::move(command);
    return;
  }
  std::optional<Index> index = replica_.Propose(Encode(command));
  if (!index) return Finish(client, number, Response::Status::kNotLeader);
  writes_.insert({*index, {replica_.term(), client, number}});
}

void Node::Finish(uint64_t client, uint64_t number, Response::Status status, Result result) {
  answer_({client, number, status, replica_.leader(), std::move(result)});
}

std::vector<const Slot*> Node::Log(Index from) const {
  std::vector<const Slot*> log;
  for (Index i = from; i <= replica_.last(); ++i) log.push_back(&replica_.at(i));
  return log;
}

void Node::Persist(Replica::Work* work) {
  if (work->ballot) storage_.Save(*work->ballot);
  if (work->install) {
    storage_.Reset(*work->install, Log(work->install->index + 1));
    snapshot_ = work->install->index;
    if (snapshot_ > applied_) {
      if (!store_.Load(work->install->data)) {
        std::fprintf(stderr, "parley: a snapshot from another node makes no sense\n");
        std::abort();
      }
      applied_ = snapshot_;
    }
  } else {
    for (Index index : work->repaired) storage_.Repair(index, replica_.at(index));
    if (work->append_from != 0) storage_.Append(work->append_from, Log(work->append_from));
  }
}

void Node::Run() {
  Replica::Work work = replica_.Take();
  for (Message& m : work.early) send_(std::move(m));
  Persist(&work);
  replica_.Persisted();
  for (Message& m : work.messages) send_(std::move(m));
  Apply();

  for (uint64_t token : work.dropped_reads) {
    auto it = asked_.find(token);
    Finish(it->second.client, it->second.number, Response::Status::kNotLeader);
    asked_.erase(it);
  }
  for (auto [token, index] : work.reads) {
    auto it = asked_.find(token);
    reads_.insert({index, std::move(it->second)});
    asked_.erase(it);
  }
  while (!reads_.empty() && reads_.begin()->first <= applied_) {
    const Command& c = reads_.begin()->second;
    Finish(c.client, c.number, Response::Status::kDone, store_.Get(c.key));
    reads_.erase(reads_.begin());
  }

  std::set<NodeId> behind(work.need_snapshot.begin(), work.need_snapshot.end());
  if (!behind.empty() && applied_ > 0) {
    std::string state = store_.Save();
    for (NodeId to : behind) {
      Message m;
      m.type = Message::Type::kSnapshot;
      m.from = options_.replica.id;
      m.to = to;
      m.term = replica_.term();
      m.ok = replica_.leads();
      m.index = applied_;
      m.index_term = *replica_.TermAt(applied_);
      m.snapshot = state;
      send_(std::move(m));
    }
  }
  MaybeSnapshot();
}

void Node::Apply() {
  while (applied_ < replica_.Applicable()) {
    ++applied_;
    const Slot& slot = replica_.at(applied_);
    if (on_apply) on_apply(applied_, {slot.term, *slot.data});
    std::optional<Result> result;
    if (!slot.data->empty()) {
      std::optional<Command> command = DecodeCommand(*slot.data);
      if (command) result = store_.Apply(*command);
    }
    while (!writes_.empty() && writes_.begin()->first <= applied_) {
      auto [index, waiting] = *writes_.begin();
      writes_.erase(writes_.begin());
      // Another leader may have put something else at this index.
      if (index == applied_ && waiting.term == slot.term && result) {
        Finish(waiting.client, waiting.number, Response::Status::kDone, *result);
      } else {
        Finish(waiting.client, waiting.number, Response::Status::kUnknown);
      }
    }
  }
}

void Node::MaybeSnapshot() {
  if (applied_ < snapshot_ + options_.snapshot_every || replica_.damaged()) return;
  snapshot_ = applied_;
  storage_.Reset({applied_, *replica_.TermAt(applied_), store_.Save()}, Log(applied_ + 1));
  if (applied_ > options_.keep) replica_.Compact(applied_ - options_.keep);
}

}  // namespace parley
