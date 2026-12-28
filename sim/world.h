#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <random>
#include <string>
#include <vector>

#include "../src/node.h"
#include "linear.h"

namespace parley {

struct Crash {};  // Thrown out of a node when its power goes.

// Keeps in mind what has been synced. A crash decides about the rest sector by sector.
class SimDisk : public Disk {
 public:
  static constexpr uint64_t kSector = 512;

  std::vector<std::string> List() override;
  std::string Read(const std::string& file, uint64_t offset, uint64_t size) override;
  uint64_t Size(const std::string& file) override;
  void Write(const std::string& file, uint64_t offset, std::string_view data) override;
  void Sync(const std::string& file) override;
  void Remove(const std::string& file) override;

  void Lose(std::mt19937_64* random);
  // Damages a random sector. Returns false if there is nothing to damage.
  bool Rot(std::mt19937_64* random);
  SimDisk Durable() const;

  // The number of writes, syncs and removals until the power goes. Negative for never.
  int64_t crash_after = -1;

 private:
  struct File {
    std::string durable;
    std::string current;
    std::vector<std::pair<uint64_t, std::string>> pending;
  };
  void Step();
  std::map<std::string, File> files_;
};

struct Statistics {
  uint64_t operations = 0;
  uint64_t entries = 0;
  uint64_t elections = 0;
  uint64_t crashes = 0;
  uint64_t crashes_while_writing = 0;
  uint64_t partitions = 0;
  uint64_t rotten_sectors = 0;
  uint64_t starts_with_damage = 0;
  uint64_t messages = 0;
  uint64_t messages_lost = 0;
  uint64_t virtual_seconds = 0;
  void operator+=(const Statistics& other);
};

// A cluster with clients, in which everything that can go wrong does. All that happens follows
// from the seed.
class World {
 public:
  explicit World(uint64_t seed, bool verbose = false);

  // Returns what went wrong, or nullopt.
  std::optional<std::string> Run();
  const Statistics& statistics() const { return stats_; }

 private:
  using Time = uint64_t;  // Microseconds.

  struct Failure {
    std::string what;
  };
  struct Server {
    SimDisk disk;
    std::unique_ptr<Node> node;
    uint64_t life = 0;  // Events for an earlier life are dropped.
    Time tick = 0;
    Time paused_until = 0;
    bool run_planned = false;
  };
  struct Client {
    uint64_t number = 0;
    uint64_t attempt = 0;
    size_t operation = 0;
    bool busy = false;
    NodeId favourite = 0;
  };
  struct Event {
    Time time;
    uint64_t order;
    std::function<void()> run;
    bool operator<(const Event& other) const {
      return std::tie(other.time, other.order) < std::tie(time, order);
    }
  };

  uint64_t Pick(uint64_t below) { return random_() % below; }
  bool Chance(double p) { return static_cast<double>(random_() >> 11) * 0x1p-53 < p; }
  void At(Time time, std::function<void()> run) { events_.push({time, order_++, std::move(run)}); }
  void Say(const std::string& what);

  void StartServer(NodeId id);
  void StopServer(NodeId id, bool while_writing);
  void Act(NodeId id, const std::function<void(Node&)>& action);
  void RunServer(NodeId id);
  void TickServer(NodeId id, uint64_t life);
  void Send(Message message);
  void Deliver(NodeId to, std::function<void(Node&)> action);

  void NextOperation(uint64_t client);
  void Try(uint64_t client);
  void Answer(NodeId from, const Response& response);

  void Trouble();
  void Heal();
  void Spoil(NodeId id);
  bool Survivable();

  void OnApply(NodeId id, Index index, const Entry& entry);
  void CheckLeader(NodeId id);
  void CheckEnd();

  std::mt19937_64 random_;
  bool verbose_;
  Time now_ = 0;
  uint64_t order_ = 0;
  std::priority_queue<Event> events_;
  std::vector<Server> servers_;
  std::vector<Client> clients_;
  std::vector<std::vector<bool>> cut_;

  // Chosen anew for every seed, so that some runs are rough in one way and some in another.
  double loss_ = 0;
  double doubled_ = 0;
  double slow_ = 0;
  double rot_ = 0;
  double coup_ = 0;
  Time trouble_every_ = 0;
  Time trouble_ends_ = 0;
  bool calm_ = false;
  Node::Options options_;

  std::vector<Operation> history_;
  struct Agreed {
    Term term;
    uint32_t checksum;
    Term when;  // The term in which somebody first applied it.
  };
  std::map<Index, Agreed> agreed_;
  std::map<Term, NodeId> leaders_;
  Statistics stats_;
};

}  // namespace parley
