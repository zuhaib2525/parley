// A cluster for the web page, slow enough to watch. The nodes are the same ones that the server
// runs, and the disks are those of the simulator. The page calls the functions at the end.

#include <algorithm>
#include <functional>
#include <memory>
#include <queue>
#include <random>
#include <string>
#include <vector>

#include "../sim/disk.h"
#include "../src/node.h"

namespace parley {
namespace {

using Time = uint64_t;  // Microseconds.

constexpr Time kMilli = 1000;
constexpr Time kTick = 240 * kMilli;
constexpr size_t kShown = 24;  // Entries of each log that the page draws.

class Live {
 public:
  Live(uint32_t nodes, uint64_t seed) : random_(seed), servers_(nodes), clients_(3) {
    cut_.assign(nodes, std::vector<bool>(nodes, false));
    for (NodeId id = 0; id < nodes; ++id) Start(id);
    for (size_t c = 0; c < clients_.size(); ++c) {
      At(1500 * kMilli + Pick(900 * kMilli), [this, c] { Next(c); });
    }
  }

  void Step(Time time) {
    Time end = now_ + time;
    while (!events_.empty() && events_.top().time <= end) {
      Event event = events_.top();
      events_.pop();
      now_ = event.time;
      event.run();
    }
    now_ = end;
  }

  void Crash(NodeId id, Time down) {
    Server& server = servers_[id];
    if (!server.node) return;
    server.node.reset();
    server.disk.Lose(&random_);
    server.planned = false;
    uint64_t life = ++server.life;
    Tell("crash", id);
    At(now_ + down, [this, id, life] {
      if (servers_[id].life == life) Start(id);
    });
  }

  void Start(NodeId id) {
    Server& server = servers_[id];
    if (server.node) return;
    Node::Options options;
    options.replica.id = id;
    options.replica.nodes = static_cast<uint32_t>(servers_.size());
    options.replica.seed = random_();
    options.replica.heartbeat_ticks = 3;
    options.snapshot_every = 40;
    options.keep = 20;
    std::string error;
    server.node = Node::Start(
        options, &server.disk, [this](Message m) { Send(std::move(m)); },
        [this](Response r) { Answer(std::move(r)); }, &error);
    if (!server.node) return Tell("refuse", id);
    uint64_t life = ++server.life;
    server.damaged = server.node->replica().damaged();
    Tell("start", id, server.damaged);
    At(now_ + Pick(kTick), [this, id, life] { Tick(id, life); });
  }

  // Destroys sectors until some data is missing. Returns false, and leaves the disk alone, if this
  // would be the last good copy of something.
  bool Rot(NodeId id) {
    Server& server = servers_[id];
    Crash(id, 2600 * kMilli);
    int hits = 0;
    for (int i = 0; i < 1500 && hits < 3; ++i) {
      SimDisk before = server.disk;
      if (!server.disk.Rot(&random_)) continue;
      std::vector<const SimDisk*> disks;
      for (const Server& other : servers_) disks.push_back(&other.disk);
      if (Damage(server.disk) > Damage(before) && Survivable(disks)) {
        ++hits;
      } else {
        server.disk = std::move(before);
      }
    }
    if (hits > 0) Tell("rot", id, hits);
    return hits > 0;
  }

  void Isolate(NodeId id) {
    for (NodeId other = 0; other < servers_.size(); ++other)
      cut_[id][other] = cut_[other][id] = true;
    Tell("cut", id);
  }

  void Join() {
    for (auto& row : cut_) row.assign(row.size(), false);
    Tell("whole", 0);
  }

  std::string TakeEvents() {
    std::string all = "[" + told_ + "]";
    told_.clear();
    return all;
  }

  std::string State() const {
    std::string s = "{\"written\":" + std::to_string(written_) +
                    ",\"checked\":" + std::to_string(checked_) +
                    ",\"wrong\":" + std::to_string(wrong_) + ",\"nodes\":[";
    for (size_t i = 0; i < servers_.size(); ++i) {
      if (i > 0) s += ",";
      const Server& server = servers_[i];
      bool cut = std::ranges::count(cut_[i], true) > 1;
      if (!server.node) {
        s += "{\"up\":false,\"cut\":" + std::to_string(cut) + "}";
        continue;
      }
      const Replica& r = server.node->replica();
      auto field = [&](const char* name, uint64_t value) {
        s += "\"" + std::string(name) + "\":" + std::to_string(value) + ",";
      };
      s += "{\"up\":true,";
      field("cut", cut);
      field("leads", r.leads());
      field("follows", r.leader() != kNobody);
      field("term", r.term());
      field("commit", r.commit());
      field("applied", server.node->applied());
      field("last", r.last());
      s += "\"log\":[";
      Index from = std::max(r.first(), r.last() < kShown ? 1 : r.last() - kShown + 1);
      for (Index index = from; index <= r.last(); ++index) {
        // Negative means damaged. Terms start at 1.
        s += (index > from ? "," : "") + std::string(r.at(index).data ? "" : "-") +
             std::to_string(r.at(index).term);
      }
      s += "]}";
    }
    return s + "]}";
  }

 private:
  struct Server {
    SimDisk disk;
    std::unique_ptr<Node> node;
    uint64_t life = 0;
    bool planned = false;
    bool damaged = false;
  };
  // Each client has a key of its own and writes 1, 2, 3 and so on. When it reads, it must get
  // exactly the last number that was confirmed. Anything else counts as wrong.
  struct Client {
    Command command;
    uint64_t confirmed = 0;
    uint64_t attempt = 0;
    NodeId favourite = 0;
    bool busy = false;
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
  void At(Time time, std::function<void()> run) { events_.push({time, order_++, std::move(run)}); }

  void Tell(const char* what, NodeId node, uint64_t amount = 0, const std::string& more = "") {
    if (!told_.empty()) told_ += ",";
    told_ += "{\"what\":\"" + std::string(what) + "\",\"node\":" + std::to_string(node) +
             ",\"amount\":" + std::to_string(amount) + more + "}";
  }

  static uint64_t Damage(const SimDisk& disk) {
    SimDisk copy = disk;
    Replica::Recovered found;
    std::string snapshot;
    std::string error;
    if (!Storage::Open(&copy, &found, &snapshot, &error)) return 0;
    auto lost = std::ranges::count_if(found.log, [](const Slot& slot) { return !slot.data; });
    return static_cast<uint64_t>(lost) + (found.snapshot_damaged ? 100 : 0);
  }

  void Act(NodeId id, const std::function<void(Node&)>& action) {
    Server& server = servers_[id];
    if (!server.node) return;
    action(*server.node);
    if (server.planned) return;
    server.planned = true;
    At(now_ + 10 * kMilli, [this, id, life = server.life] {
      if (servers_[id].life != life || !servers_[id].node) return;
      servers_[id].planned = false;
      Node& node = *servers_[id].node;
      bool led = node.replica().leads();
      node.Run();
      if (!led && node.replica().leads()) Tell("lead", id, node.replica().term());
      if (servers_[id].damaged && !node.replica().damaged()) {
        servers_[id].damaged = false;
        Tell("repaired", id);
      }
    });
  }

  void Tick(NodeId id, uint64_t life) {
    if (servers_[id].life != life) return;
    Act(id, [](Node& node) { node.Tick(); });
    At(now_ + kTick - 20 * kMilli + Pick(40 * kMilli), [this, id, life] { Tick(id, life); });
  }

  void Send(Message m) {
    Time flight = 420 * kMilli + Pick(160 * kMilli);
    bool lost = cut_[m.from][m.to];
    std::string more =
        ",\"to\":" + std::to_string(m.to) + ",\"ms\":" + std::to_string(flight / kMilli) +
        ",\"lost\":" + std::to_string(lost) + ",\"entries\":" + std::to_string(m.entries.size());
    Tell("send", m.from, static_cast<uint64_t>(m.type), more);
    if (lost) return;
    At(now_ + flight, [this, m = std::move(m)] {
      if (!cut_[m.from][m.to]) Act(m.to, [&](Node& node) { node.Receive(m); });
    });
  }

  void Next(size_t c) {
    Client& client = clients_[c];
    Command& command = client.command;
    command.client = c + 1;
    ++command.number;
    command.key = "client" + std::to_string(c);
    command.kind = Pick(3) == 0 ? Command::Kind::kGet : Command::Kind::kPut;
    command.value = std::to_string(client.confirmed + 1);
    client.busy = true;
    Try(c);
  }

  void Try(size_t c) {
    Client& client = clients_[c];
    uint64_t attempt = ++client.attempt;
    At(now_ + 120 * kMilli, [this, to = client.favourite, command = client.command] {
      Act(to, [&](Node& node) { node.Request(command); });
    });
    At(now_ + 3500 * kMilli, [this, c, attempt] {
      Client& client = clients_[c];
      if (!client.busy || client.attempt != attempt) return;
      client.favourite = static_cast<NodeId>(Pick(servers_.size()));
      Try(c);
    });
  }

  void Answer(Response r) {
    At(now_ + 120 * kMilli, [this, r = std::move(r)] {
      Client& client = clients_[r.client - 1];
      if (!client.busy || r.number != client.command.number) return;
      if (r.status != Response::Status::kDone) {
        client.favourite =
            r.leader != kNobody ? r.leader : static_cast<NodeId>(Pick(servers_.size()));
        uint64_t attempt = ++client.attempt;
        At(now_ + 500 * kMilli, [this, c = r.client - 1, attempt] {
          if (clients_[c].busy && clients_[c].attempt == attempt) Try(c);
        });
        return;
      }
      client.busy = false;
      if (client.command.kind == Command::Kind::kPut) {
        ++client.confirmed;
        ++written_;
        Tell("written", client.favourite);
      } else {
        ++checked_;
        std::string expected = client.confirmed ? std::to_string(client.confirmed) : "";
        if (r.result.value != expected) ++wrong_;
      }
      At(now_ + 150 * kMilli + Pick(500 * kMilli), [this, c = r.client - 1] { Next(c); });
    });
  }

  std::mt19937_64 random_;
  Time now_ = 0;
  uint64_t order_ = 0;
  std::priority_queue<Event> events_;
  std::vector<Server> servers_;
  std::vector<Client> clients_;
  std::vector<std::vector<bool>> cut_;
  std::string told_;
  uint64_t written_ = 0;
  uint64_t checked_ = 0;
  uint64_t wrong_ = 0;
};

std::unique_ptr<Live> live;
std::string text;

}  // namespace
}  // namespace parley

#define EXPORT(name) __attribute__((export_name(#name)))

using parley::live;
using parley::text;

EXPORT(begin) void Begin(uint32_t nodes, uint32_t seed) {
  live = std::make_unique<parley::Live>(nodes, seed);
}
EXPORT(step) void Step(double ms) { live->Step(static_cast<uint64_t>(ms * 1000)); }
EXPORT(crash) void Crash(uint32_t id) { live->Crash(id, 9'000'000); }
EXPORT(start) void Start(uint32_t id) { live->Start(id); }
EXPORT(rot) int Rot(uint32_t id) { return live->Rot(id); }
EXPORT(isolate) void Isolate(uint32_t id) { live->Isolate(id); }
EXPORT(join) void Join() { live->Join(); }

// Text is read from memory at the address, with the length from size().
EXPORT(events) const char* Events() { return (text = live->TakeEvents()).data(); }
EXPORT(state) const char* State() { return (text = live->State()).data(); }
EXPORT(size) uint32_t Size() { return static_cast<uint32_t>(text.size()); }
