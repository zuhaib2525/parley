#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "disk.h"
#include "replica.h"
#include "storage.h"
#include "store.h"

namespace parley {

struct Response {
  enum class Status : uint8_t {
    kDone,
    kNotLeader,  // Not carried out here. `leader` may know more.
    kUnknown,    // It may still be carried out. Sending it again with the same number is safe.
  };
  uint64_t client = 0;
  uint64_t number = 0;
  Status status = Status::kUnknown;
  NodeId leader = kNobody;
  Result result;
};

// One server without network and clock: the protocol, the disk and the stored data.
class Node {
 public:
  struct Options {
    Replica::Config replica;
    Index snapshot_every = 100'000;  // Entries.
    Index keep = 10'000;             // Entries kept in memory for nodes that are a bit behind.
  };
  using Send = std::function<void(Message)>;
  using Answer = std::function<void(Response)>;

  // Returns null if the disk is in a state in which the node must not take part.
  static std::unique_ptr<Node> Start(const Options& options, Disk* disk, Send send, Answer answer,
                                     std::string* error);

  void Tick() { replica_.Tick(); }
  void Receive(const Message& message) { replica_.Receive(message); }
  void Request(Command command);

  // Does everything that follows from the calls since the last time. Calling it once for many
  // messages and requests is what makes them share a sync of the disk.
  void Run();

  const Replica& replica() const { return replica_; }
  const Store& store() const { return store_; }
  Index applied() const { return applied_; }

  // Called with every entry in the order in which they are applied. For tests.
  std::function<void(Index, const Entry&)> on_apply;

 private:
  Node(const Options& options, Storage storage, Replica::Recovered found, Send send, Answer answer);

  void Persist(Replica::Work* work);
  void Apply();
  void Finish(uint64_t client, uint64_t number, Response::Status status, Result result = {});
  void MaybeSnapshot();
  std::vector<const Slot*> Log(Index from) const;

  Options options_;
  Storage storage_;
  Replica replica_;
  Store store_;
  Send send_;
  Answer answer_;

  Index applied_ = 0;
  Index snapshot_ = 0;

  struct Waiting {
    Term term;
    uint64_t client;
    uint64_t number;
  };
  std::multimap<Index, Waiting> writes_;
  std::map<uint64_t, Command> asked_;    // Reads that wait for a majority.
  std::multimap<Index, Command> reads_;  // Reads that wait for an index to be applied.
  uint64_t next_token_ = 0;
};

}  // namespace parley
